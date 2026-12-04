#!/bin/bash
# Lists the analysis tools available in this WSL installation.
for tool in gcc g++ clang clang++ clang-tidy cppcheck valgrind afl-fuzz flawfinder scan-build python3 pip3; do
    printf '%-12s ' "$tool"
    if command -v "$tool" >/dev/null 2>&1; then
        "$tool" --version 2>/dev/null | head -1
    else
        echo '-'
    fi
done
echo
lsb_release -d 2>/dev/null
if sudo -n true 2>/dev/null; then
    echo 'sudo: no password needed'
else
    echo 'sudo: password required'
fi
echo "user: $(whoami)"
