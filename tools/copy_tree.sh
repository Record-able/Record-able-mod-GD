#!/bin/bash
# Brings a copy of the project's files up to date, to build from. It lies on Ubuntu's own disk, /mnt/c is slow.
# Usage: copy_tree.sh <folder> <copy>
#
# Files are compared by what is in them. Only one that differs is written, and it gets the time of now, so that everything made
# from it is built again. A file that mv, cp -p or tar put back has an old time, and Ninja would keep what was built from the other.
set -euo pipefail
FROM=${1:?Usage: copy_tree.sh <folder> <copy>}
TO=${2:?Usage: copy_tree.sh <folder> <copy>}
mkdir -p "$TO"
# No build reads these: the results, the history, our papers.
rsync --recursive --links --checksum --delete --exclude=/build --exclude=/.git --exclude=/.superpowers --exclude=/docs "$FROM/" "$TO/"
