# For the tests of our own tools. Source it, call expect for every case and summary at the end.
CASES=0
WRONG=0

expect() {  # <what is tested> <exit code> <text that has to be in the output> <command>...
    local what=$1 code=$2 text=$3 output ended
    shift 3
    output=$("$@" 2>&1)
    ended=$?
    CASES=$((CASES + 1))
    if [ $ended = "$code" ] && [[ $output == *"$text"* ]]; then return; fi
    WRONG=$((WRONG + 1))
    printf 'wrong: %s\n  expected exit code %s and: %s\n  got exit code %s and: %s\n' "$what" "$code" "$text" $ended "$output"
}

summary() {
    if [ $WRONG != 0 ]; then echo "$WRONG of $CASES cases are wrong"; exit 1; fi
    echo "$CASES cases"
}
