# [Claude] source files of one build target in a barebear spec: its own objects, plus the members of the
# static libraries it links (whole archives; ld would pull only the members it needs)
# jq -r --arg t <target> -f target_sources.jq barebear.json
.build_context.base_directory as $b
| .objects as $o
| .build_targets as $bt
| $bt[$t].CC as $cc
| (
	($cc.objects // [] | map("\($cc.path)/\(.)")),
	($cc.static_libs // [] | map(select(. != "--")) | map($bt["\($cc.path)/\(.)"].AR // [])
		| map(.[] | .path as $ap | .input[] | "\($ap)/\(.)") )
  )
| .[]
| $o[.] // empty
| "\($b)/\(.path)/\(.srcfile)"
