#!/bin/sh
set -eu
case " $RENEWED_DOMAINS " in
  *" remotex.astrogate.online "*) nginx -t && systemctl reload nginx ;;
esac
