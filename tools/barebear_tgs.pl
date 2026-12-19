#!/usr/bin/perl
# [Claude] 0.9.0 barebear spec -> translation group list for Sandlion
#
# Converts a barebear build spec (JSON) into a tab-separated line format that Sandlion reads without a
# JSON dependency. Stand-in until the SQLite form of the spec is finished.
#
# Usage: barebear_tgs.pl [-i barebear.json] [-o out.tgs] [-v]
#	-i	the barebear spec (default ./barebear.json)
#	-o	output file (default stdout)
#	-v	also report objects outside the build (crt objects)
#
# Output format, one record per line, fields separated by a tab, empty fields kept; every O, L, N and G line
# belongs to the T line above it. Paths are relative to the B directory, normalized (no . or .. components).
# [Claude] 0.9.0 step 8.2 O, L, N and G lines are in the order of the link command, as ld reads its inputs; an
# archive or library placed more than once has a line for every placement (ld searches it again there).
#	B	<base directory>				first line, the spec's build_context.base_directory
#	T	<kind>	<output>	<soname>		a translation group: kind is ar, so or exe; soname from
#							-Wl,-soname (or -h), empty when there is none
#	O	<object output>	<srcfile>			an object of the TG and the source it was compiled from
#	L	<whole_archive 0|1>	<archive>	<cc_name>	a static archive the TG links
#	N	<library>	<cc_name>			a shared library the TG needs (DT_NEEDED)
#	G	<start|end>					-Wl,--start-group (-() and -Wl,--end-group (-)): ld
#							searches the archives between them until none adds an
#							undefined symbol ([Claude] 0.9.0 step 8.2)#
#	V	<version script>				[Claude] 0.9.0 6a -Wl,--version-script=X (or
#							--version-script X) of a CC target, each in order, right
#							after its T line; relative to B when it lies inside it
# kind: AR entries are ar; CC entries with -shared in their args are so, other CC entries exe.
# L and N name a target of the build by its output, or a library from outside the build by cc_name (the -l
# name: -lz and /usr/lib/x86_64-linux-gnu/libz.so are both z), the other field empty. whole_archive is 1 when
# the archive's placeholder (<static_libs>, ...) sits between -Wl,--whole-archive and -Wl,--no-whole-archive.
# An object is written once, at its first placement.
#
# Call graph:
#	main
#	 |-load_spec
#	 |  |-JSON::PP::decode_json
#	 |  `-norm_path
#	 |-index_spec
#	 |  |-norm_path
#	 |  |-so_name
#	 |  |  `-wl_tokens
#	 |  `-version_scripts
#	 |     |-wl_tokens
#	 |     `-rel_path
#	 `-write_target
#	    |-target_links
#	    |  |-arg_groups
#	    |  |-add_member
#	    |  |  |-rel_path
#	    |  |  |  `-norm_path
#	    |  |  |-resolve_target
#	    |  |  |-cc_name
#	    |  |  `-add_link
#	    |  `-add_lib
#	    |     |-resolve_target
#	    |     `-add_link
#	    `-ar_members
#	       `-add_member

use strict;
use warnings;
use Getopt::Std;
use JSON::PP;

my %opts = (
	i	=> './barebear.json',
	o	=> '-',
);

my $Spec;		# the decoded spec, see load_spec
my $Base;		# build_context.base_directory
my %Objects;		# see index_spec
my %Targets;		# see index_spec
my %ByName;		# see index_spec
my %Counts = (
	external	=> 0,		# objects outside the build (crt objects)
	unresolved	=> 0,
	nosource	=> 0,
);
my $Verbose = 0;

# load_spec: read and decode the spec file (the sketch shows only the keys this script reads)
# %$Spec = {
#     build_context => {
#         base_directory => <string>,
#     },
#     build_targets => {
#         $key => {                             # path/output as barebear wrote it (not normalized)
#             AR => [                           # one entry per ar invocation
#                 {
#                     input  => [
#                         <string>,             # object, relative to path
#                     ],
#                     output => [
#                         <string>,
#                     ],
#                     path   => <string>,       # working directory, relative to base_directory
#                     args   => [
#                         <string>,
#                     ],
#                 },
#             ],
#             CC => {                           # either AR or CC, never both
#                 output      => <string>,
#                 path        => <string>,
#                 objects     => [
#                     <string>,                 # relative to path; "--" separates input groups
#                 ],
#                 static_libs => [
#                     <string>,
#                 ],
#                 shared_libs => [
#                     <string>,
#                 ],
#                 args        => [
#                     <string>,                 # <objects>, <static_libs>, <shared_libs> placeholders
#                 ],
#             },
#         },
#     },
#     objects => {
#         $key => {                             # path/output as barebear wrote it
#             srcfile => <string>,              # relative to path
#             output  => <string>,
#             path    => <string>,
#         },
#     },
# }
sub load_spec {
	my ($file) = @_;
	my $text;

	open(my $fh, '<', $file) or die "$file: $!\n";
	local $/;
	$text = <$fh>;
	close($fh);

	$Spec = decode_json($text);
	$Base = norm_path($Spec->{build_context}{base_directory});
}

# norm_path: lexically normalize a path, dropping . components and folding dir/.. pairs
sub norm_path {
	my ($path) = @_;
	my $abs    = ($path =~ m{^/}) ? '/' : '';
	my @out;

	for my $c (split(m{/+}, $path)) {
		next if ($c eq '' || $c eq '.');
		if ($c eq '..' && @out && $out[-1] ne '..') {
			pop(@out);
		} elsif ($c eq '..' && $abs) {
			next;
		} else {
			push(@out, $c);
		}
	}
	return $abs . join('/', @out);
}

# rel_path: normalize dir/path to a path relative to the base directory; undef when it lies outside it
sub rel_path {
	my ($dir, $path) = @_;
	my $p = ($path =~ m{^/}) ? norm_path($path) : norm_path("$dir/$path");

	if ($p =~ m{^/}) {
		return undef if (index($p, "$Base/") != 0);
		$p = substr($p, length($Base) + 1);
	}
	return undef if ($p =~ m{^\.\./} || $p eq '..');
	return $p;
}

# index_spec: index objects and targets by normalized path, and targets by file name
# %Objects = {
#     $path => <string>,                        # normalized object output => normalized srcfile,
# }                                             # '' for objects without a source (ld -r -b binary)
# %Targets = {
#     $path => {                                # normalized target output
#         kind    => <string>,                  # ar, so, exe
#         so_name => <string>,                  # soname of an so, '' when it has none and for ar, exe
#         scripts => [                          # [Claude] 0.9.0 6a version scripts of a CC target, in order
#             <string>,                         # relative to the base, or absolute outside it
#         ],
#         spec    => <hash>,                    # the target's AR or CC value in %$Spec
#     },
# }
# %ByName = {
#     $name => [                                # file name of a target output
#         <string>,                             # normalized target output
#     ],
# }
sub index_spec {
	my $objs = $Spec->{objects};
	my $bt   = $Spec->{build_targets};

	# keyed by the spec key (path/output): barebear leaves output out for objects compiled without -o
	for my $key (keys(%$objs)) {
		my $o = $objs->{$key};

		$Objects{norm_path($key)} = defined($o->{srcfile}) ? norm_path("$o->{path}/$o->{srcfile}") : '';
	}

	for my $key (keys(%$bt)) {
		my $t = $bt->{$key};
		my ($path, $name);

		$path = norm_path($key);
		if (exists($t->{AR})) {
			$Targets{$path} = {
				kind	=> 'ar',
				so_name	=> '',
				scripts	=> [],		# [Claude] 0.9.0 6a
				spec	=> $t->{AR},
			};
		} else {
			my $shared = grep { $_ eq '-shared' } @{$t->{CC}{args}};

			$Targets{$path} = {
				kind	=> $shared ? 'so' : 'exe',
				so_name	=> $shared ? so_name($t->{CC}{args}) : '',
				scripts	=> [version_scripts($t->{CC})],		# [Claude] 0.9.0 6a
				spec	=> $t->{CC},
			};
		}
		($name) = $path =~ m{([^/]+)$};
		push(@{$ByName{$name}}, $path);
	}
}

# wl_tokens: the linker options of a CC target's args, in order (every -Wl,a,b split at its commas)
sub wl_tokens {
	my ($args) = @_;
	my @tokens;

	for my $a (@$args) {
		next if ($a !~ m{^-Wl,(.*)$});
		push(@tokens, split(/,/, $1));
	}
	return @tokens;
}

# so_name: the soname a CC target's args give its output: -soname X, -soname=X, -h X; '' when none
# (libtool passes "-Wl,-soname" and "-Wl,libcurl.so.4" as two args, so the tokens are taken across args)
sub so_name {
	my ($args) = @_;
	my @tokens = wl_tokens($args);

	for my $i (0 .. $#tokens) {
		my $w = $tokens[$i];

		return $1 if ($w =~ m{^--?soname=(.+)$});
		return $tokens[$i + 1] if (($w eq '-soname' || $w eq '--soname' || $w eq '-h') && $i < $#tokens);
	}
	return '';
}

# [Claude] 0.9.0 6a version_scripts: the version scripts a CC target's args give ld, in order:
# --version-script=X, --version-script X (the tokens taken across args, as for so_name); relative to the base
# when inside it, else normalized absolute; a relative X is taken from the link's directory
sub version_scripts {
	my ($cc) = @_;
	my @tokens = wl_tokens($cc->{args});
	my @scripts;

	for my $i (0 .. $#tokens) {
		my $w = $tokens[$i];
		my $script;

		if ($w =~ m{^--?version-script=(.+)$}) {
			$script = $1;
		} elsif (($w eq '--version-script' || $w eq '-version-script') && $i < $#tokens) {
			$script = $tokens[$i + 1];
		}
		next if (!defined($script));

		my $rel = rel_path($cc->{path}, $script);

		if (defined($rel)) {
			push(@scripts, $rel);
		} elsif ($script =~ m{^/}) {
			push(@scripts, norm_path($script));
		} else {
			push(@scripts, norm_path("$cc->{path}/$script"));
		}
	}
	return @scripts;
}

# cc_name: the -l name of a library file: /usr/lib/x86_64-linux-gnu/libz.so -> z,
# libsysprof-capture-4.a -> sysprof-capture-4
sub cc_name {
	my ($path) = @_;
	my ($name) = $path =~ m{([^/]+)$};

	$name =~ s{^lib}{};
	$name =~ s{\.so(\.[0-9.]+)?$}{};
	$name =~ s{\.a$}{};
	return $name;
}

# add_link: record one placement of a static or needed library of a target in the link order
# [Claude] 0.9.0 step 8.2 every placement is kept, with its own whole_archive: ld searches an archive again
# where it is placed again
# @$inputs = [                                  # the target's inputs in link command order
#     {
#         type  => <string>,                    # O object, L static archive, N shared library, G group mark
#         path  => <string>,                    # O: object; L, N: target output, '' outside the build
#         cc    => <string>,                    # L, N: cc_name, '' for a target of the build
#         whole => <number>,                    # L: 0 or 1
#         mark  => <string>,                    # G: start or end
#     },
# ]
sub add_link {
	my ($inputs, $type, $path, $cc, $whole) = @_;

	push(@$inputs, {
		type	=> $type,
		path	=> $path,
		cc	=> $cc,
		whole	=> $whole,
	});
}

# resolve_target: find the target a linked library path names
# Tries the exact path, then a versioned file of the same name in the same directory
# (libcurl.so -> libcurl.so.4.8.0, the link a libtool or meson build leaves), then a unique target of
# that name or versioned name anywhere in the build (installed copies, e.g. postfix lib/ -> src/global/).
sub resolve_target {
	my ($path) = @_;
	my ($dir, $name) = $path =~ m{^(?:(.*)/)?([^/]+)$};
	my @hits;

	return $path if (exists($Targets{$path}));

	$dir = defined($dir) ? "$dir/" : '';
	for my $cand (keys(%ByName)) {
		next if (index($cand, "$name.") != 0 && $cand ne $name);
		for my $t (@{$ByName{$cand}}) {
			return $t if ($t eq "$dir$cand");
			push(@hits, $t);
		}
	}
	return $hits[0] if (@hits == 1);
	return undef;
}

# add_member: classify one entry of a target's input lists and record it in @$inputs (see add_link)
# An object is an O input; an archive or shared library (also one given as an object) an L or N input, a
# library outside the build by its cc_name; an object outside the build is dropped.
sub add_member {
	my ($t, $dir, $item, $whole, $inputs) = @_;
	my $p = rel_path($dir, $item);
	my $l;

	if (!defined($p)) {
		if ($item =~ m{\.a$}) {
			add_link($inputs, 'L', '', cc_name($item), $whole);
		} elsif ($item =~ m{\.so(\.[0-9.]+)?$}) {
			add_link($inputs, 'N', '', cc_name($item), 0);
		} else {
			$Counts{external}++;
			print(STDERR "$t: external $item\n") if ($Verbose);
		}
		return;
	}
	if (exists($Objects{$p})) {
		push(@$inputs, {
			type	=> 'O',
			path	=> $p,
		});
		return;
	}

	$l = resolve_target($p);
	if (!defined($l) || $Targets{$l}{kind} eq 'exe') {
		$Counts{unresolved}++;
		print(STDERR "$t: unresolved $item\n");
		return;
	}
	if ($Targets{$l}{kind} eq 'ar') {
		add_link($inputs, 'L', $l, '', $whole);
	} else {
		add_link($inputs, 'N', $l, '', 0);
	}
}

# add_lib: record a -l library: a shared library of the build when exactly one carries that name
# (libfoo.so or a versioned libfoo.so.N), otherwise a library from outside the build by its cc_name
sub add_lib {
	my ($inputs, $name) = @_;
	my $l = resolve_target("lib$name.so");

	if (defined($l) && $Targets{$l}{kind} eq 'so') {
		add_link($inputs, 'N', $l, '', 0);
	} else {
		add_link($inputs, 'N', '', $name, 0);
	}
}

# arg_groups: split a CC input list into its "--" separated groups
sub arg_groups {
	my ($list) = @_;
	my @groups = ([]);

	for my $i (@{$list // []}) {
		if ($i eq '--') {
			push(@groups, []);
		} else {
			push(@{$groups[-1]}, $i);
		}
	}
	return \@groups;
}

# target_links: walk a CC target's args, placing its input groups at their placeholders and its -l
# libraries where they stand
# Each placeholder instance consumes the next group of its list; the whole_archive state at that point
# applies to the group. Groups no placeholder consumed are still added, with whole_archive 0.
# [Claude] 0.9.0 step 8.2 --start-group/-( and --end-group/-) become G inputs where they stand
sub target_links {
	my ($t, $cc, $inputs) = @_;
	my $args   = $cc->{args};
	my %groups = (
		'<objects>'	=> arg_groups($cc->{objects}),
		'<static_libs>'	=> arg_groups($cc->{static_libs}),
		'<shared_libs>'	=> arg_groups($cc->{shared_libs}),
	);
	my $whole  = 0;

	for my $i (0 .. $#$args) {
		my $a = $args->[$i];

		if ($a =~ m{^-l(.+)$}) {
			add_lib($inputs, $1);
			next;
		}
		if ($a eq '-l' && $i < $#$args) {
			add_lib($inputs, $args->[$i + 1]);
			next;
		}
		if ($a =~ m{^-Wl,(.*)$}) {
			for my $w (split(/,/, $1)) {
				$whole = 1 if ($w eq '--whole-archive');
				$whole = 0 if ($w eq '--no-whole-archive');
				# [Claude] 0.9.0 step 8.2
				if ($w eq '--start-group' || $w eq '-(') {
					push(@$inputs, {
						type	=> 'G',
						mark	=> 'start',
					});
				}
				if ($w eq '--end-group' || $w eq '-)') {
					push(@$inputs, {
						type	=> 'G',
						mark	=> 'end',
					});
				}
			}
			next;
		}
		next if (!exists($groups{$a}) || !@{$groups{$a}});

		for my $item (@{shift(@{$groups{$a}})}) {
			add_member($t, $cc->{path}, $item, $whole, $inputs);
		}
	}

	for my $ph (sort(keys(%groups))) {
		for my $g (@{$groups{$ph}}) {
			for my $item (@$g) {
				add_member($t, $cc->{path}, $item, 0, $inputs);
			}
		}
	}
}

# ar_members: collect the inputs of every ar invocation of an AR target
sub ar_members {
	my ($t, $ar, $inputs) = @_;

	for my $inv (@$ar) {
		for my $item (@{$inv->{input}}) {
			add_member($t, $inv->{path}, $item, 0, $inputs);
		}
	}
}

# write_target: print one T record with its O, L, N and G lines in link order
sub write_target {
	my ($out, $t) = @_;
	my $tg = $Targets{$t};
	my (@inputs, %seen);

	if ($tg->{kind} eq 'ar') {
		ar_members($t, $tg->{spec}, \@inputs);
	} else {
		target_links($t, $tg->{spec}, \@inputs);
	}

	print($out "T\t$tg->{kind}\t$t\t$tg->{so_name}\n");
	for my $script (@{$tg->{scripts}}) {		# [Claude] 0.9.0 6a
		print($out "V\t$script\n");
	}
	for my $in (@inputs) {
		if ($in->{type} eq 'O') {
			next if ($seen{$in->{path}}++);
			if ($Objects{$in->{path}} eq '') {
				$Counts{nosource}++;
				next;
			}
			print($out "O\t$in->{path}\t$Objects{$in->{path}}\n");
		} elsif ($in->{type} eq 'L') {
			print($out "L\t$in->{whole}\t$in->{path}\t$in->{cc}\n");
		} elsif ($in->{type} eq 'N') {
			print($out "N\t$in->{path}\t$in->{cc}\n");
		} else {
			print($out "G\t$in->{mark}\n");
		}
	}
}

# main: convert the spec named by -i into the TG list written to -o
sub main {
	my $out;

	getopts('i:o:v', \%opts) or die "usage: $0 [-i barebear.json] [-o out.tgs] [-v]\n";
	$Verbose = 1 if ($opts{v});

	load_spec($opts{i});
	index_spec();

	if ($opts{o} eq '-') {
		$out = \*STDOUT;
	} else {
		open($out, '>', $opts{o}) or die "$opts{o}: $!\n";
	}

	print($out "B\t$Base\n");
	for my $t (sort(keys(%Targets))) {
		write_target($out, $t);
	}
	close($out) if ($opts{o} ne '-');

	print(STDERR "external objects: $Counts{external}, unresolved: $Counts{unresolved}, ",
		"objects without source: $Counts{nosource}\n");
}

main();
