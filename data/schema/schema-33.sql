-- Earlier Akousma databases at version 32 predate this index.
CREATE INDEX IF NOT EXISTS idx_playlist_items_playlist_uuid ON playlist_items (playlist, uuid);

ALTER TABLE playlists ADD COLUMN sort_column INTEGER NOT NULL DEFAULT -1;

ALTER TABLE playlists ADD COLUMN sort_order INTEGER NOT NULL DEFAULT 0;

UPDATE schema_version SET version=33;
