#!/bin/bash
# Real sites' pages, saved, run offline through browser.nb (the person,
# 2026-12-08: "real world pages offline"; "run through till you get a
# 70-80% score"). The pages are Mozilla Readability's saved test pages
# (real sites: Wikipedia, BBC, NYTimes, ...), fetched into DIR (not kept
# in the repository: copies of other people's sites). A page passes if
# it shows links and every link and form control is a button on it.
# tools/realpages.sh [DIR]   (needs raw.githubusercontent.com and the
# live sites below)
DIR=${1:-build/realpages}; mkdir -p "$DIR"
NAMES="wikipedia wikipedia-2 bbc-1 nytimes-1 nytimes-3 medium-1 mozilla-1 ars-1
wapo-1 guardian-1 cnn cnet theverge lwn-1 ietf-1 gitlab-blog google-sre-book-1
daringfireball-1 dropbox-blog v8-blog yahoo-1 msn telegraph seattletimes-1
webmd-1 wordpress tumblr engadget heise lemonde-1 mercurial quanta-1 salon-1
breitbart buzzfeed-1 ebb-org royal-road wikia"
for n in $NAMES; do
  [ -s "$DIR/$n.html" ] || curl -s -m 30 -o "$DIR/$n.html" \
    https://raw.githubusercontent.com/mozilla/readability/main/test/test-pages/$n/source.html
done
# Live sites as they are today (the person, 2026-12-08: "wikipedia bbc
# and cnn, pick something heavy .js"; YouTube builds nearly all of its
# page with scripts). Fetched once into DIR, never kept in the repository.
UA="Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 Chrome/120 Safari/537.36"
for u in live-wiki-moon=https://en.wikipedia.org/wiki/Moon live-bbc=https://www.bbc.com/news \
         live-cnn=https://edition.cnn.com/ live-youtube=https://www.youtube.com/; do
  n=${u%%=*}; [ -s "$DIR/$n.html" ] || curl -sL -m 60 -A "$UA" -o "$DIR/$n.html" "${u#*=}"
done
make -s build/tests/browsertest >/dev/null 2>&1 || exit 2
pass=0; all=0
for f in "$DIR"/*.html; do
  all=$((all+1))
  o=$(timeout 300 build/tests/browsertest modules/shell/browser.nb modules/shell/http.nb --page "$f" 2>&1); rc=$?
  l=$(echo "$o" | tail -1); nl=$(echo "$l" | sed -n 's/.*bytes, \([0-9]*\) links.*/\1/p')
  if [ $rc = 0 ] && [ "${nl:-0}" -gt 0 ] && ! echo "$o" | grep -q trap; then pass=$((pass+1)); else echo "FAIL $l"; fi
done
echo "score $pass/$all = $((pass*100/all))%"
