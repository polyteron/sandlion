# sapling: libclang collector for the Sapling schema
#
# LLVM_CONFIG picks the libclang to build against, e.g. make LLVM_CONFIG=llvm-config-18
# [Claude] macros.cpp reads clang's C++ objects, so it builds with that clang's C++ flags and links
# libclang-cpp; the binary carries that clang's library directory as its rpath

LLVM_CONFIG	?= /usr/lib/llvm-23/bin/llvm-config
CC		?= cc
CXX		?= c++

LLVM_LIBDIR	:= $(shell $(LLVM_CONFIG) --libdir)

CFLAGS		+= -std=gnu11 -Wall -O2 -g -Iinclude -Idb $(shell pkg-config --cflags glib-2.0 sqlite3) -I$(shell $(LLVM_CONFIG) --includedir)
CXXFLAGS	+= $(shell $(LLVM_CONFIG) --cxxflags) -Wall -O2 -Iinclude -Idb $(shell pkg-config --cflags glib-2.0 sqlite3)
LDFLAGS		+= -Wl,-rpath,$(LLVM_LIBDIR)
LDLIBS		+= $(shell pkg-config --libs glib-2.0 sqlite3) -L$(LLVM_LIBDIR) -lclang -lclang-cpp $(shell $(LLVM_CONFIG) --libs)

OBJS		= sapling.o files.o locations.o preprocessor.o statements.o expressions.o cfg.o macros.o types.o tgs.o entities.o link.o db/sql.o

# linked as C++ for macros.o
sapling: $(OBJS)
	$(CXX) $(LDFLAGS) -o $@ $(OBJS) $(LDLIBS)

# The schema is built into the binary
db/schema.h: db/sapling.sql
	cd db && xxd -i -n sapling_sql sapling.sql > schema.h.tmp && mv schema.h.tmp schema.h

# [Claude] 0.9.0 the build's types.db schema, the same way
db/types_schema.h: db/types.sql
	cd db && xxd -i -n types_sql types.sql > types_schema.h.tmp && mv types_schema.h.tmp types_schema.h

db/sql.o: db/schema.h db/types_schema.h

$(OBJS): include/sapling.h

clean:
	rm -f sapling $(OBJS) db/schema.h db/types_schema.h

.PHONY: clean
