#!/bin/sh
# Count effective code lines added by each lab branch relative to upstream,
# excluding reports, docs, and generated files.  Used for the "AI-generated
# code share" table in the AI-Lab report.
set -e
cd "$(dirname "$0")/../.."

for b in util syscall pgtbl traps cow lock ai-lab; do
    base=$(git merge-base "$b" "upstream/$b" 2>/dev/null || true)
    if [ -z "$base" ]; then
        echo "$b: no upstream base"
        continue
    fi
    stats=$(git diff --numstat "$base..$b" -- \
        'kernel/*.c' 'kernel/*.h' 'user/*.c' 'user/*.h' 'user/*.pl' \
        Makefile 2>/dev/null | awk '{a+=$1; d+=$2} END {printf "%d %d", a, d}')
    add=$(echo "$stats" | cut -d' ' -f1)
    del=$(echo "$stats" | cut -d' ' -f2)
    echo "$b: +$add -$del"
done

echo "---"
echo "AI-Lab specific (probes + cachebench + policy code), vs the"
echo "lab6-submitted tag:"
git diff --numstat lab6-submitted..HEAD -- \
    'kernel/*.c' 'kernel/*.h' 'user/*.c' 'user/*.h' 'user/*.pl' 2>/dev/null |
    awk '{a+=$1; d+=$2} END {printf "ai-lab delta: +%d -%d\n", a, d}'
