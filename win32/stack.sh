#!/bin/sh

# The Windows patch stack as a merging-rebase (Git for Windows' scheme).
# Each sync puts the stack on a new base above a marker: a merge whose
# parents are the new base and the old tip, with the base's tree. So the
# branch only fast-forwards, every old stack stays reachable, and the
# current stack is always <marker>..HEAD.
#
# stack.sh base          Print the stack's base: the newest marker, or for
#                        a branch not converted yet its merge base with
#                        $UPSTREAM (default upstream/master).
# stack.sh sync <base>   Rebuild the current branch's stack on <base> (a
#                        branch, tag or commit), squashing fixup! commits.
#                        Stops on a conflict like any rebase: resolve, then
#                        git rebase --continue.
#
# Fix a patch with git commit --fixup and push it as it is; the next sync
# squashes it. A new release branch is a sync of a copy of the windows
# branch onto the upstream tag:
# git switch -c release-3.8 windows && win32/stack.sh sync 3.8

UPSTREAM=${UPSTREAM:-upstream/master}
MARKER='Start the Windows patch stack on '

die()
{
	echo "stack.sh: $*" >&2
	exit 1
}

usage()
{
	die "usage: stack.sh base | stack.sh sync <base>"
}

stack_base()
{
	m=$(git rev-list -1 --first-parent --merges --grep="^$MARKER" HEAD) ||
	    exit 1
	if [ -n "$m" ]; then
		echo "$m"
	else
		git merge-base HEAD "$UPSTREAM" || die "no merge base with $UPSTREAM"
	fi
}

case "$1" in
base)
	[ $# -eq 1 ] || usage
	stack_base
	;;
sync)
	[ $# -eq 2 ] || usage
	new=$(git rev-parse --verify --quiet "$2^{commit}") ||
	    die "no commit $2"
	git diff --quiet && git diff --cached --quiet ||
	    die "uncommitted changes"
	old=$(stack_base) || exit 1
	tip=$(git rev-parse HEAD) || exit 1
	short=$(git rev-parse --short=8 "$new") || exit 1
	marker=$(git commit-tree "$new^{tree}" -p "$new" -p "$tip" \
	    -m "$MARKER$short.") || exit 1
	GIT_SEQUENCE_EDITOR=: exec git rebase -i --autosquash --empty=drop \
	    --onto "$marker" "$old"
	;;
*)
	usage
	;;
esac
