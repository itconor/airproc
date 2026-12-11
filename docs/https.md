# Putting the page on https

AirProc's own web server speaks plain http. For https, run a reverse proxy
on the same computer: the proxy holds the certificate, visitors talk https
to it, and it passes the requests to AirProc on 127.0.0.1.

The nginx set-up is in use on a real server with a Let's Encrypt
certificate. The Caddy set-ups have not been run against a real Caddy by the
project yet; what has been tested for them is how AirProc treats the requests
such a proxy sends.

## Before you start

1. On the computer AirProc runs on, open the page, go to **Access** and set
   a password.
2. Leave **Allow access from the network** switched **off**. The proxy
   reaches AirProc on this computer itself; only the proxy needs to be
   reachable from outside.

AirProc asks a visitor to log in when the request did not come straight
from a browser on the same computer. It decides that from two things the
proxy sends: an `X-Forwarded-For` header, and a `Host` header that is not
`localhost` or `127.0.0.1`. Caddy sends both without being told. nginx sends
neither unless the configuration below says so, and **without them every
visitor would be let in with no login**. After setting up, check it: open
the https address from another computer and make sure the login page
appears.

To take that risk away altogether, start AirProc with `--behind-proxy`
(add it to the `ExecStart` line of the service, or to the shortcut). Then
nothing counts as "this computer": every visitor logs in whatever the proxy
sends or leaves out, and a browser on the computer itself logs in too. Set
the password first, while you still can without one. Wrong passwords are
then counted against the address the proxy reports, not against the proxy.

When the proxy also sends `X-Forwarded-Proto: https` (both examples do),
the login cookie is marked Secure, so the browser never sends it over
plain http.

## Caddy

Caddy gets and renews a certificate by itself.

With a public name that points at this computer, and ports 80 and 443
reachable from the internet (certificate from Let's Encrypt):

    airproc.example.com {
        reverse_proxy 127.0.0.1:8740 {
            flush_interval -1
        }
    }

On a private network, with a name or address that the internet cannot see
(certificate from Caddy's own authority; browsers warn until that
authority's root certificate is installed on them):

    airproc.studio.lan {
        tls internal
        reverse_proxy 127.0.0.1:8740 {
            flush_interval -1
        }
    }

Save it as `Caddyfile` and start Caddy with `caddy run` in that folder.
`flush_interval -1` passes the Listen audio on without holding it back.

## nginx

You supply the certificate and key (from your own authority, or from
Let's Encrypt with certbot).

    server {
        listen 443 ssl;
        server_name airproc.example.com;

        ssl_certificate     /etc/ssl/airproc/fullchain.pem;
        ssl_certificate_key /etc/ssl/airproc/privkey.pem;

        client_max_body_size 5m;          # preset and Stereo Tool file imports

        location / {
            proxy_pass http://127.0.0.1:8740;
            proxy_http_version 1.1;
            proxy_set_header Host              $host;                       # needed: see above
            proxy_set_header X-Forwarded-For   $proxy_add_x_forwarded_for;  # needed: see above
            proxy_set_header X-Forwarded-Proto $scheme;
            proxy_buffering off;          # the Listen audio
            proxy_read_timeout 60s;
        }
    }

    server {
        listen 80;
        server_name airproc.example.com;
        return 301 https://$host$request_uri;
    }

## Things to know

- The page must be at the top of its own name (`https://airproc.example.com/`),
  not in a folder of another site (`https://example.com/airproc/`).
- Wrong-password lockout goes by the address AirProc sees, which is the
  proxy's. Five wrong passwords from anyone lock everyone coming through the
  proxy out for a minute.
- A playout system sending now-playing text through the proxy gives the
  password as HTTP Basic with each request, any user name:
  `https://playout:PASSWORD@airproc.example.com/api/nowplaying?artist=..&title=..`
  One on the same computer as AirProc can keep using
  `http://127.0.0.1:8740/api/nowplaying` with no password.
- AES67, Livewire, PTP and Icecast do not go through the proxy.
