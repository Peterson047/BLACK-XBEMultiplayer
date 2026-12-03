#!/bin/sh
# Writes the ISO access rule from the environment before nginx starts.
#   BLACK_DISC_ACCESS=private  only BLACK_DISC_ALLOW (space-separated IPs/CIDRs)  [default]
#   BLACK_DISC_ACCESS=public   anyone who can reach the page
#   BLACK_DISC_ACCESS=off      nobody (players pick a local ISO)
set -eu
out=/etc/nginx/conf.d/disc-access.inc
: > "$out"
case "${BLACK_DISC_ACCESS:-private}" in
  public) echo 'allow all;' >> "$out" ;;
  private)
    for cidr in ${BLACK_DISC_ALLOW:-}; do
      case "$cidr" in
        *[!0-9a-fA-F:./]*|'') echo "invalid BLACK_DISC_ALLOW entry: $cidr" >&2; exit 1 ;;
      esac
      printf 'allow %s;\n' "$cidr" >> "$out"
    done
    echo 'deny all;' >> "$out" ;;
  off) echo 'deny all;' >> "$out" ;;
  *) echo 'BLACK_DISC_ACCESS must be private, public or off' >&2; exit 1 ;;
esac
echo "black: ISO access ${BLACK_DISC_ACCESS:-private}"
