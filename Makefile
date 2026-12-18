# sandlion: libclang collector for the Sandlion schema ([Claude] 0.9.0 5d was sapling)
#
# LLVM_CONFIG picks the libclang to build against, e.g. make LLVM_CONFIG=llvm-config-18
# [Claude] the binary carries that clang's library directory as its rpath
# [Claude] 0.9.0 plain C against libclang: macros.cpp (clang's C++ objects, libclang-cpp) is in holding, with the
# Makefile that built it (holding/Makefile.macros)

LLVM_CONFIG	?= /usr/lib/llvm-23/bin/llvm-config
CC		?= cc

LLVM_LIBDIR	:= $(shell $(LLVM_CONFIG) --libdir)

CFLAGS		+= -std=gnu11 -Wall -O2 -g -Iinclude -Idb -Istore $(shell pkg-config --cflags glib-2.0 sqlite3) -I$(shell $(LLVM_CONFIG) --includedir)
LDFLAGS		+= -Wl,-rpath,$(LLVM_LIBDIR)
LDLIBS		+= $(shell pkg-config --libs glib-2.0 sqlite3) -L$(LLVM_LIBDIR) -lclang

# [Claude] 0.9.0 5d the db layer (db/, was db/sql.o); 5e the store layer (store/)
OBJS		= sandlion.o cursors.o macros.o files.o statements.o expressions.o cfg.o types.o tgs.o entities.o link.o archives.o \
		  db/db.o db/db_schema.o db/db_write.o db/db_read.o db/db_link.o db/db_signature.o \
		  store/store.o store/files.o store/literals.o store/entities.o store/functions.o store/types.o

# [Claude] 0.9.0 6 tools/tu_symbols (test/symbols_test.sh) is built with it
all: sandlion tools/tu_symbols

sandlion: $(OBJS)
	$(CC) $(LDFLAGS) -o $@ $(OBJS) $(LDLIBS)

# [Claude] 0.9.0 6 a consumer of db/sandlion.h: the db layer's read side only
TOOL_OBJS	= tools/tu_symbols.o db/db.o db/db_read.o

tools/tu_symbols: $(TOOL_OBJS)
	$(CC) $(LDFLAGS) -o $@ $(TOOL_OBJS) $(shell pkg-config --libs glib-2.0 sqlite3)

tools/tu_symbols.o: db/sandlion.h

# The schema is built into the binary
db/schema.h: db/sandlion.sql
	cd db && xxd -i -n sandlion_sql sandlion.sql > schema.h.tmp && mv schema.h.tmp schema.h

# [Claude] 0.9.0 the build's types.db schema, the same way
db/types_schema.h: db/types.sql
	cd db && xxd -i -n types_sql types.sql > types_schema.h.tmp && mv types_schema.h.tmp types_schema.h

db/db_schema.o: db/schema.h db/types_schema.h

$(OBJS): include/collector.h db/db_internal.h db/sandlion.h store/store.h

clean:
	rm -f sandlion tools/tu_symbols tools/tu_symbols.o $(OBJS) db/schema.h db/types_schema.h

.PHONY: all clean
