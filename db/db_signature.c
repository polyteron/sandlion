// [Claude] 0.9.0 5e.4 db_signature.c: the content hash and signature format: what goes into a checksum (strings with
// their NUL, numbers as decimal strings) and how a checksum becomes a stored signature. No SQL: types.c's content
// hashes, store/types.c's type signatures and db_store_typespace's composition signatures all use it
//
// checksum_add_int ── checksum_add_str
// signature_finish

#include<stdio.h>
#include<string.h>
#include<stdint.h>
#include<glib.h>

#include "collector.h"

/////////////////////////////////
// Content hashes and signatures: strings go in with their NUL, numbers as decimal strings ([Claude] 0.9.0 5d one
// pair for both, was hash_add_* and signature_add_*; 5e.4 from types.c)
void checksum_add_str(GChecksum *ck, const char *str) {

	g_checksum_update(ck, (const guchar *) str, strlen(str) + 1);
}

/////////////////////////////////
// A number into a checksum, as its decimal string
void checksum_add_int(GChecksum *ck, long value) {

	char buf[32];
	snprintf(buf, sizeof(buf), "%ld", value);
	checksum_add_str(ck, buf);
}

/////////////////////////////////
// [Claude] The signature: the first 8 bytes of the SHA1, big-endian; frees the checksum
// [Claude] 0.9.0 5d from types.c: the format type_signatures and types.db store, used by both (5e.4 from db_write.c)
int64_t signature_finish(GChecksum *ck) {

	guint8		digest[20];
	gsize		len = sizeof(digest);
	uint64_t	value = 0;

	g_checksum_get_digest(ck, digest, &len);
	g_checksum_free(ck);
	for(int i = 0; i < 8; i++)
		value = (value << 8) | digest[i];

	return (int64_t) value;
}
