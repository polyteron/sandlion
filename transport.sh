#!/usr/bin/bash

#tar cz archives.c cfg.c cursors.c db dev entities.c expressions.c files.c holding include link.c macros.c Makefile sandlion.c statements.c test tgs.c tools types.c > sandion.tgz

#scp sandlion.tgz deneb:/home/ikonict/apps/sandlion

rsync -avP /home/ikonict/code/sandlion deneb:/home/ikonict/apps
