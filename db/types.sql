-- [Claude] 0.9.0 types.db: the type space of one build, written by sandlion -T after each TG run
--
-- One file per build (the TG list's B directory). Each TG database keeps its own type definitions; this is only
-- the index of them by type signature (type_signatures in db/sandlion.sql), and the typespace's own signature.
-- A TG run replaces that TG's rows and its own composition signature, and clears the typespace signature; the run that finds every TG of the list
-- (its T lines) indexed computes it. The typespace signature names the typespace: anything built on it is valid
-- only while it matches.

-- KEY/VALUES
-- schema_version	(SCHEMA_VERSION in include/collector.h, written when the database is made)

----------------------------------------
DROP TABLE IF EXISTS "meta";
----------------------------------------
CREATE TABLE "meta" (
        key             TEXT,
        value           TEXT
) STRICT;

-- One row
----------------------------------------
DROP TABLE IF EXISTS "typespace";
----------------------------------------
CREATE TABLE "typespace" (
	-- the build base directory, the TG list's B line
	base		TEXT NOT NULL,
	-- the first 8 bytes of the SHA1, big-endian, as a signed integer, over the build's distinct type
	-- signatures in ascending (signed) order, each as 8 bytes big-endian; NULL until every TG is indexed
	signature	INTEGER
) STRICT;

-- The TGs indexed, by output relative to base, as the TG list's T lines (and -g) name them
----------------------------------------
DROP TABLE IF EXISTS "build_tgs";
----------------------------------------
CREATE TABLE "build_tgs" (
	id		INTEGER PRIMARY KEY,
	v_filepath	TEXT NOT NULL UNIQUE,
	-- the TG's composition signature when it was indexed: as typespace.signature, over the TG's own distinct
	-- type signatures. Recomputed from the TG database's type_signatures, a mismatch means that database has
	-- changed since; the typespace signature then no longer holds, for that TG's part only
	signature	INTEGER
) STRICT;

-- Where each type is: the TG database, and the type's table (kind, as type_signatures) and id in it
----------------------------------------
DROP TABLE IF EXISTS "type_index";
----------------------------------------
CREATE TABLE "type_index" (
	signature	INTEGER NOT NULL,
	tg_id		INTEGER NOT NULL REFERENCES build_tgs(id),
	kind		INTEGER NOT NULL,
	type_id		INTEGER NOT NULL,
	PRIMARY KEY (signature, tg_id, kind, type_id)
) WITHOUT ROWID, STRICT;
CREATE INDEX "type_index_tg" ON "type_index" (tg_id);
