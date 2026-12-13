#!/usr/bin/perl
# [Claude] 0.9.0 barebear spec -> translation group list for Sapling
#
# Converts a barebear build spec (JSON) into a tab-separated line format that Sapling reads without a
# JSON dependency. Stand-in until the SQLite form of the spec is finished.
#
# Usage: barebear_tgs.pl [-i barebear.json] [-o out.tgs] [-v]
#	-i	the barebear spec (default ./barebear.json)
#	-o	output file (default stdout)
#	-v	also report references outside the build (system libraries, crt objects)
#
# Output format, one record per line, fields separated by a tab; every O and L line belongs to the T line
# above it. Paths are relative to the B directory, normalized (no . or .. components).
#	B	<base directory>			first line, the spec's build_context.base_directory
#	T	<kind>	<output>			a translation group: kind is ar, so or exe
#	O	<object output>	<srcfile>		an object of the TG and the source it was compiled from
#	L	<static|dynamic>	<whole_archive 0|1>	<linked target output>
#
# kind: AR entries are ar; CC entries with -shared in their args are so, other CC entries exe.
# L kind follows the linked target (ar -> static, so -> dynamic). whole_archive is 1 when the library's
# placeholder (<static_libs>, ...) sits between -Wl,--whole-archive and -Wl,--no-whole-archive.
#
# Call graph:
#	main
#	 |-load_spec
#	 |  |-JSON::PP::decode_json
#	 |  `-norm_path
#	 |-index_spec
#	 |  `-norm_path
#	 `-write_target
#	    |-target_links
#	    |  |-arg_groups
#	    |  `-add_member
#	    |     |-rel_path
#	    |     |  `-norm_path
#	    |     `-resolve_target
#	    `-ar_members
#	       |-rel_path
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
	external	=> 0,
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
#         kind => <string>,                     # ar, so, exe
#         spec => <hash>,                       # the target's AR or CC value in %$Spec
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
				spec	=> $t->{AR},
			};
		} else {
			my $shared = grep { $_ eq '-shared' } @{$t->{CC}{args}};

			$Targets{$path} = {
				kind	=> $shared ? 'so' : 'exe',
				spec	=> $t->{CC},
			};
		}
		($name) = $path =~ m{([^/]+)$};
		push(@{$ByName{$name}}, $path);
	}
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

# add_member: classify one entry of a target's input lists and record it
# An object goes to @$objs; a library (or an archive given as an object) goes to the links of the
# target, keeping the first position and whole_archive if any placement had it.
sub add_member {
	my ($t, $dir, $item, $whole, $objs, $links, $order) = @_;
	my $p = rel_path($dir, $item);
	my $l;

	if (!defined($p)) {
		$Counts{external}++;
		print(STDERR "$t: external $item\n") if ($Verbose);
		return;
	}
	if (exists($Objects{$p})) {
		push(@$objs, $p);
		return;
	}

	$l = resolve_target($p);
	if (!defined($l)) {
		$Counts{unresolved}++;
		print(STDERR "$t: unresolved $item\n");
		return;
	}
	if (!exists($links->{$l})) {
		$links->{$l} = $whole;
		push(@$order, $l);
	} elsif ($whole) {
		$links->{$l} = 1;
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

# target_links: walk a CC target's args, placing its input groups at their placeholders
# Each placeholder instance consumes the next group of its list; the whole_archive state at that point
# applies to the group. Groups no placeholder consumed are still added, with whole_archive 0.
sub target_links {
	my ($t, $cc, $objs, $links, $order) = @_;
	my %groups = (
		'<objects>'	=> arg_groups($cc->{objects}),
		'<static_libs>'	=> arg_groups($cc->{static_libs}),
		'<shared_libs>'	=> arg_groups($cc->{shared_libs}),
	);
	my $whole  = 0;

	for my $a (@{$cc->{args}}) {
		if ($a =~ m{^-Wl,(.*)$}) {
			for my $w (split(/,/, $1)) {
				$whole = 1 if ($w eq '--whole-archive');
				$whole = 0 if ($w eq '--no-whole-archive');
			}
			next;
		}
		next if (!exists($groups{$a}) || !@{$groups{$a}});

		for my $item (@{shift(@{$groups{$a}})}) {
			add_member($t, $cc->{path}, $item, $whole, $objs, $links, $order);
		}
	}

	for my $ph (sort(keys(%groups))) {
		for my $g (@{$groups{$ph}}) {
			for my $item (@$g) {
				add_member($t, $cc->{path}, $item, 0, $objs, $links, $order);
			}
		}
	}
}

# ar_members: collect the inputs of every ar invocation of an AR target
sub ar_members {
	my ($t, $ar, $objs, $links, $order) = @_;

	for my $inv (@$ar) {
		for my $item (@{$inv->{input}}) {
			add_member($t, $inv->{path}, $item, 0, $objs, $links, $order);
		}
	}
}

# write_target: print one T record with its O and L lines
sub write_target {
	my ($out, $t) = @_;
	my $tg    = $Targets{$t};
	my (@objs, %links, @order, %seen);

	if ($tg->{kind} eq 'ar') {
		ar_members($t, $tg->{spec}, \@objs, \%links, \@order);
	} else {
		target_links($t, $tg->{spec}, \@objs, \%links, \@order);
	}

	print($out "T\t$tg->{kind}\t$t\n");
	for my $o (@objs) {
		next if ($seen{$o}++);
		if ($Objects{$o} eq '') {
			$Counts{nosource}++;
			next;
		}
		print($out "O\t$o\t$Objects{$o}\n");
	}
	for my $l (@order) {
		my $kind = ($Targets{$l}{kind} eq 'ar') ? 'static' : 'dynamic';

		print($out "L\t$kind\t$links{$l}\t$l\n");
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

	print(STDERR "external references: $Counts{external}, unresolved: $Counts{unresolved}, ",
		"objects without source: $Counts{nosource}\n");
}

main();
