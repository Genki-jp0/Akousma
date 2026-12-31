/*
   Strawberry Music Player
   This file was part of Amarok.
   Copyright 2003-2004, Max Howell <max.howell@methylblue.com>
   Copyright 2009-2012, David Sansome <me@davidsansome.com>
   Copyright 2010, 2012, 2014, John Maguire <john.maguire@gmail.com>
   Copyright 2017, Santiago Gil
   Copyright 2018-2026, Jonas Kvinge <jonas@jkvinge.net>

   Strawberry is free software: you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation, either version 3 of the License, or
   (at your option) any later version.

   Strawberry is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with Strawberry.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "config.h"

#include "analyzerbase.h"

#include <algorithm>
#include <cstdint>
#include <cmath>

#include <atomic>
#include <memory>

#include <QObject>
#include <QWidget>
#include <QPointer>
#include <QThread>
#include <QLibrary>
#include <QElapsedTimer>
#include <QPainter>
#include <QColor>
#include <QPalette>
#include <QBasicTimer>
#include <QShowEvent>
#include <QHideEvent>
#include <QTimerEvent>
#include <QEvent>
#include <QResizeEvent>
#include <QPixmap>
#include <QRectF>
#include <QSize>

#include "engine/enginebase.h"

#ifdef Q_OS_WIN
// Calls AnalyzerBase::Tick() on the GUI thread once per monitor refresh. DwmFlush() blocks until the Desktop Window Manager has finished its next
// frame, so this follows the real refresh of the monitor instead of a timer that drifts against it. It is looked up at runtime so nothing needs linking.
class VsyncTicker : public QThread {
 public:
  explicit VsyncTicker(AnalyzerBase *analyzer, const int fallback_ms, QObject *parent = nullptr)
      : QThread(parent), analyzer_(analyzer), stop_(false), fallback_ms_(fallback_ms), pending_(std::make_shared<std::atomic<bool>>(false)) {}

  // The interval used while DwmFlush() is not working
  void SetFallback(const int ms) { fallback_ms_ = ms; }

  void Stop() {
    stop_ = true;
    wait(1000);  // DwmFlush() returns within a frame; if it ever does not, the thread is left to finish on its own
  }

 protected:
  void run() override {
    using DwmFlushFunction = long (__stdcall *)();
    QLibrary dwmapi(QStringLiteral("dwmapi"));
    DwmFlushFunction dwm_flush = dwmapi.load() ? reinterpret_cast<DwmFlushFunction>(dwmapi.resolve("DwmFlush")) : nullptr;

    QElapsedTimer since_last_tick;
    since_last_tick.start();

    while (!stop_) {
      // A failed call (HRESULT < 0, for example when composition is not available) must not turn into a busy loop:
      // fall back to a timer-like interval, which also follows the refresh rate that is reported for the monitor
      if (!dwm_flush || dwm_flush() < 0) {
        QThread::msleep(static_cast<unsigned long>(qMax(1, fallback_ms_.load())));
      }
      else if (since_last_tick.nsecsElapsed() < 2000000) {
        // Returning much faster than any monitor refreshes means the call is not waiting for a refresh (remote session, no composition...)
        QThread::usleep(static_cast<unsigned long>((2000000 - since_last_tick.nsecsElapsed()) / 1000));
      }
      since_last_tick.restart();
      if (stop_) break;

      // Skip ticks while the GUI thread has not handled the previous one yet, so a slow paint cannot build up a backlog
      if (pending_->exchange(true)) continue;
      const std::shared_ptr<std::atomic<bool>> pending = pending_;
      QPointer<AnalyzerBase> analyzer = analyzer_;
      if (!analyzer) break;
      QMetaObject::invokeMethod(analyzer.data(), [pending, analyzer]() {
        pending->store(false);
        if (analyzer) analyzer->Tick();
      }, Qt::QueuedConnection);
    }
  }

 private:
  QPointer<AnalyzerBase> analyzer_;
  std::atomic<bool> stop_;
  std::atomic<int> fallback_ms_;
  std::shared_ptr<std::atomic<bool>> pending_;
};
#endif  // Q_OS_WIN
namespace {
constexpr int kDefaultTimeout = 40;
constexpr double kDemoWaveEnd = 200.0;
constexpr double kDemoEnd = 1000.0;
}  // namespace

AnalyzerBase::AnalyzerBase(QWidget *parent, const uint scope_size)
    : QWidget(parent),
      fht_(new FHT(scope_size)),
      engine_(nullptr),
      lastscope_(512),
      analyzed_scope_(lastscope_),
      new_frame_(false),
      is_playing_(false),
      timeout_(40),
      vsync_(false),
      vsync_ticker_(nullptr),
      last_frame_ms_(-1.0),
      frame_interval_ms_(0.0),
      frame_samples_(0),
      demo_position_(kDemoWaveEnd),
      pixmap_device_pixel_ratio_(0.0),
      shown_(false),
      engine_state_(EngineBase::State::Empty),
      idle_state_(EngineBase::State::Empty),
      idle_frames_(0) {

  setAttribute(Qt::WA_OpaquePaintEvent, true);

}

AnalyzerBase::~AnalyzerBase() {
  StopTimers();
  delete fht_;
}

void AnalyzerBase::set_engine(SharedPtr<EngineBase> engine) {

  if (engine_) {
    QObject::disconnect(&*engine_, nullptr, this, nullptr);
  }

  engine_ = engine;

  if (engine_) {
    engine_state_ = engine_->state();
    QObject::connect(&*engine_, &EngineBase::StateChanged, this, &AnalyzerBase::EngineStateChanged);
  }

  RestartTimers();

}

void AnalyzerBase::EngineStateChanged(const EngineBase::State state) {

  engine_state_ = state;
  RestartTimers();

}

bool AnalyzerBase::event(QEvent *e) {

  const bool result = QWidget::event(e);

  // The analyzer draws on a new canvas with the next frame.
  if (e->type() == QEvent::Resize) {
    RestartTimers();
  }

  return result;

}

void AnalyzerBase::showEvent(QShowEvent *e) {
  Q_UNUSED(e)
  shown_ = true;
  RestartTimers();
}

void AnalyzerBase::hideEvent(QHideEvent *e) {
  Q_UNUSED(e)
  shown_ = false;
  StopTimers();
}

void AnalyzerBase::StartTimers() {

  if (timer_.isActive() || vsync_ticker_) return;

#ifdef Q_OS_WIN
  if (vsync_) {
    vsync_ticker_ = new VsyncTicker(this, timeout_);
    QObject::connect(vsync_ticker_, &QThread::finished, vsync_ticker_, &QObject::deleteLater);
    vsync_ticker_->start();
    return;
  }
#endif

  timer_.start(timeout(), Qt::PreciseTimer, this);

}

void AnalyzerBase::StopTimers() {

  timer_.stop();

#ifdef Q_OS_WIN
  if (vsync_ticker_) {
    // The thread deletes itself when it is done (see StartTimers)
    vsync_ticker_->Stop();
    vsync_ticker_ = nullptr;
  }
#endif

}

void AnalyzerBase::SetVsync(const bool vsync) {

  if (vsync_ == vsync) return;
  vsync_ = vsync;
  last_frame_ms_ = -1.0;
  frame_samples_ = 0;
  StopTimers();
  RestartTimers();

}

void AnalyzerBase::Tick() {

  if (IsIdle()) {
    StopTimers();
    return;
  }
  if (vsync_) MeasureFrameInterval();

  new_frame_ = true;
  update();

}

void AnalyzerBase::MeasureFrameInterval() {

  if (!frame_clock_.isValid()) frame_clock_.start();
  const double now = static_cast<double>(frame_clock_.nsecsElapsed()) / 1e6;

  // Ignore long gaps (window hidden, computer busy, display asleep): they say nothing about the refresh rate
  if (last_frame_ms_ >= 0.0 && now - last_frame_ms_ < 250.0) {
    const double interval = now - last_frame_ms_;
    frame_interval_ms_ = frame_samples_ == 0 ? interval : frame_interval_ms_ + (interval - frame_interval_ms_) / 16.0;
    ++frame_samples_;
  }
  last_frame_ms_ = now;

  // Enough frames measured and it differs from the interval the animation is using: follow the measurement.
  // The margin keeps it from flipping back and forth between two neighbouring values.
  if (frame_samples_ >= 30 && qAbs(frame_interval_ms_ - timeout_) > 0.6) {
    timeout_ = qMax(1, qRound(frame_interval_ms_));
    framerateChanged();
  }

}

// Starts to draw new frames again, until the analyzer is idle.
// Not while the window is minimized, the analyzer gets a hide event then, but isVisible() is still true.
void AnalyzerBase::RestartTimers() {

  idle_frames_ = 0;
  if (shown_) {
    StartTimers();
  }

}

// The number of frames until the analyzer doesn't change anymore when paused or stopped, or -1 when it always changes, like for demo().
int AnalyzerBase::IdleFrames(const EngineBase::State state) const {
  return state == EngineBase::State::Paused ? 1 : -1;
}

// The engine can report that it's playing before its state is playing, so both are checked, otherwise the timers would be stopped again before playback started.
bool AnalyzerBase::IsIdle() const {

  if (!engine_ || engine_state_ == EngineBase::State::Playing) return false;

  const EngineBase::State state = engine_->state();
  if (state == EngineBase::State::Playing || state != idle_state_) return false;

  const int idle_frames = IdleFrames(state);
  return idle_frames >= 0 && idle_frames_ >= idle_frames;

}

void AnalyzerBase::ChangeTimeout(const int timeout) {

  timeout_ = timeout;
  last_frame_ms_ = -1.0;
  frame_samples_ = 0;
#ifdef Q_OS_WIN
  if (vsync_ticker_) vsync_ticker_->SetFallback(timeout);
#endif
  // In vsync mode the timer is not running (on Windows) and the timeout only sets the speed of the animation until the real interval is measured
  if (timer_.isActive()) {
    timer_.stop();
    timer_.start(timeout_, Qt::PreciseTimer, this);
  }

}

void AnalyzerBase::paintEvent(QPaintEvent *e) {

  if (devicePixelRatioF() != pixmap_device_pixel_ratio_) {
    pixmap_device_pixel_ratio_ = devicePixelRatioF();
    QResizeEvent resize_event(size(), size());
    resizeEvent(&resize_event);
    RestartTimers();
  }

  QPainter p(this);
  p.fillRect(e->rect(), palette().color(QPalette::Window));

  if (!engine_) return;

  const EngineBase::State state = engine_->state();
  if (state != idle_state_) {
    idle_state_ = state;
    idle_frames_ = 0;
  }
  if (new_frame_) {
    ++idle_frames_;
  }

  switch (state) {
    case EngineBase::State::Playing:{
      is_playing_ = true;

      // The widget is also painted between the frames, like when the window is resized, then the scope isn't used, since it continues with the next samples each time.
      if (!new_frame_) {
        analyze(p, analyzed_scope_, new_frame_);
        break;
      }

      const EngineBase::Scope &thescope = engine_->scope(timeout_);
      size_t i = 0;

      // convert to mono here - our built in analyzers need mono, but the engines provide interleaved pcm
      // Clamp to the samples actually available so a short scope buffer can't be read past its end.
      const size_t scope_frames = thescope.size() / 2;
      for (uint x = 0; static_cast<int>(x) < fht_->size() && x < scope_frames; ++x) {
        lastscope_[x] = static_cast<float>(thescope[i] + thescope[i + 1]) / (2 * (1U << 15U));
        i += 2;
      }
      // The rest is silent, otherwise it would be the already transformed values of the last frame, which would grow each time they are transformed again.
      if (scope_frames < lastscope_.size()) {
        std::fill(lastscope_.begin() + static_cast<Scope::difference_type>(scope_frames), lastscope_.end(), 0.0F);
      }

      transform(lastscope_);
      analyze(p, lastscope_, new_frame_);

      // The scope can be resized by transform(), like to the bands shown by the analyzer, so it's kept as it was analyzed, before it's resized back for the next samples.
      // Otherwise the analyzer would be given the samples together with the bands while paused, and show the bands squeezed together.
      analyzed_scope_ = lastscope_;
      lastscope_.resize(static_cast<size_t>(fht_->size()));

      break;
    }
    case EngineBase::State::Paused:
      is_playing_ = false;
      analyze(p, analyzed_scope_, new_frame_);
      break;

    default:
      is_playing_ = false;
      demo(p);
  }

  new_frame_ = false;

}

// Shows a wave which rises when stopped, then nothing for a while before the next one, at the same speed with all framerates.
void AnalyzerBase::demo(QPainter &p) {

  if (new_frame_) {
    demo_position_ += FrameStep();
    if (demo_position_ >= kDemoEnd) {
      demo_position_ = 0.0;
    }
  }

  if (demo_position_ < kDemoWaveEnd) {
    Scope s(32);

    const double dt = demo_position_ / kDemoWaveEnd;
    for (uint i = 0; i < s.size(); ++i) {
      s[i] = static_cast<float>(dt * (sin(M_PI + (i * M_PI) / static_cast<double>(s.size())) + 1.0));
    }

    analyze(p, s, new_frame_);
  }
  else {
    analyze(p, Scope(32, 0), new_frame_);
  }

}

// With fewer values than the input, each value is the highest of the values it covers, otherwise some values would be skipped, and a single tone wouldn't be shown.
void AnalyzerBase::interpolate(const Scope &in_scope, Scope &out_scope) {

  if (out_scope.size() < in_scope.size()) {
    for (size_t i = 0; i < out_scope.size(); ++i) {
      const size_t first = i * in_scope.size() / out_scope.size();
      const size_t last = (i + 1) * in_scope.size() / out_scope.size();
      out_scope[i] = *std::max_element(in_scope.begin() + static_cast<Scope::difference_type>(first), in_scope.begin() + static_cast<Scope::difference_type>(last));
    }
    return;
  }

  double pos = 0.0;
  const double step = static_cast<double>(in_scope.size()) / static_cast<double>(out_scope.size());

  for (uint i = 0; i < out_scope.size(); ++i, pos += step) {
    const double error = pos - std::floor(pos);
    const uint64_t offset = static_cast<uint64_t>(pos);

    uint64_t indexLeft = offset + 0;

    if (indexLeft >= in_scope.size()) {
      indexLeft = in_scope.size() - 1;
    }

    uint64_t indexRight = offset + 1;

    if (indexRight >= in_scope.size()) {
      indexRight = in_scope.size() - 1;
    }

    out_scope[i] = in_scope[indexLeft] * (1.0F - static_cast<float>(error)) + in_scope[indexRight] * static_cast<float>(error);
  }

}

// How far a movement which is 1 for each frame with the default framerate goes in a frame, so it takes the same time with all framerates.
double AnalyzerBase::FrameStep() const {

  return static_cast<double>(timeout_) / kDefaultTimeout;

}

// Returns the width of the columns without the space between them, they are wider when the maximum number of columns doesn't fill the width of the analyzer.
// It's the same whole number of pixels for all columns, so there can be fewer columns than the maximum.
int AnalyzerBase::ScaledColumnWidth(const int analyzer_width, const int column_width, const int max_columns) {
  return std::max(column_width, ((analyzer_width + max_columns) / max_columns) - 1);
}

// Returns a pixmap with the size in device independent pixels and the device pixel ratio of the widget, so what's drawn on it is sharp on high DPI screens.
QPixmap AnalyzerBase::CreatePixmap(const QSize &size) {

  const qreal device_pixel_ratio = devicePixelRatioF();
  pixmap_device_pixel_ratio_ = device_pixel_ratio;

  QPixmap pixmap(size * device_pixel_ratio);
  pixmap.setDevicePixelRatio(device_pixel_ratio);

  return pixmap;

}

// The source rectangle of QPainter::drawPixmap() is in the pixels of the pixmap, not in device independent pixels, so it's scaled with the device pixel ratio of the pixmap.
// A width or height of 0 or below means the rest of the pixmap, like for QPainter::drawPixmap(), and is kept.
QRectF AnalyzerBase::PixmapRect(const QPixmap &pixmap, const qreal source_x, const qreal source_y, const qreal source_width, const qreal source_height) {

  const qreal device_pixel_ratio = pixmap.devicePixelRatio();

  return QRectF(source_x * device_pixel_ratio, source_y * device_pixel_ratio, source_width > 0 ? source_width * device_pixel_ratio : source_width, source_height > 0 ? source_height * device_pixel_ratio : source_height);

}

// Draw the outline of a rectangle and a horizontal line with the same pixels as QPainter::drawRect() and QPainter::drawLine() with a pen of width 1 without scaling, from x to x + outline_width and from y to y + outline_height.
// A pen is centered on the edges of the pixels on high DPI screens, so it covers half of two pixels, the rectangles which are filled cover the pixels exactly.
void AnalyzerBase::DrawPixelOutline(QPainter &p, const int x, const int y, const int outline_width, const int outline_height, const QColor &color) {

  p.fillRect(x, y, outline_width + 1, 1, color);
  p.fillRect(x, y + outline_height, outline_width + 1, 1, color);
  p.fillRect(x, y, 1, outline_height + 1, color);
  p.fillRect(x + outline_width, y, 1, outline_height + 1, color);

}

void AnalyzerBase::DrawPixelLine(QPainter &p, const int x1, const int x2, const int y, const QColor &color) {

  p.fillRect(std::min(x1, x2), y, qAbs(x2 - x1) + 1, 1, color);

}

void AnalyzerBase::changeEvent(QEvent *e) {

  if (e->type() == QEvent::PaletteChange) {
    paletteChange();
    update();
    RestartTimers();
  }

  QWidget::changeEvent(e);

}

void AnalyzerBase::timerEvent(QTimerEvent *e) {

  QWidget::timerEvent(e);
  if (e->timerId() != timer_.timerId()) {
    return;
  }

  Tick();

}
