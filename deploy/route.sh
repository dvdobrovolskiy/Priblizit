set -eu
cd ~/priblizit
route=priblizit.dobrovolskiy.com.caddy
dir=/opt/infra/Caddyfile.d
if test -e "$dir/$route"; then
    cmp "$route" "$dir/$route"
else
    docker run --rm --network none -i --entrypoint sh -v "$dir:/routes" "$(docker inspect -f '{{.Image}}' caddy)" -c 'set -Ce; cat > /routes/priblizit.dobrovolskiy.com.caddy' < "$route"
fi
docker exec caddy caddy validate --config /etc/caddy/Caddyfile >/dev/null 2>&1
docker exec caddy caddy reload --config /etc/caddy/Caddyfile
