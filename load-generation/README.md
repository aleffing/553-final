# Load generation

Ported from the course repo (`cse453-au25/`) so the Lab 2 load generator can drive the ESP32 server.

- `wrk2/`: the course's modified wrk2 (adds `-D const|exp` and the "Sent Requests/sec (Load)" line).
  Copied unchanged, minus the prebuilt object files and binaries.
- `workloads/`: the Lab 2 scripts. **One change:** request paths are relative (`"/get-detail?..."`
  instead of `url .. "/get-detail?..."`). The course wrk2 sets `url` to the full URL, which puts
  `GET http://host/...` on the request line. Go accepts that form, but the ESP's `esp_http_server`
  does not route it.
- `samples/`: the CSVs the scripts read via `./samples/...`. **Run wrk from this folder.**

## Setup (WSL2 / Ubuntu)

```bash
sudo apt update
sudo apt install -y build-essential libssl-dev zlib1g-dev unzip luarocks lua5.1 liblua5.1-0-dev
sudo luarocks --lua-version=5.1 install luasocket   # the scripts require("socket")

cd /mnt/c/Users/aleff/Desktop/college/cse553/553-final/load-generation/wrk2
make clean && make
```

## Run

```bash
cd /mnt/c/Users/aleff/Desktop/college/cse553/553-final/load-generation
IP=192.168.137.57

curl -s http://$IP/reset-stats
./wrk2/wrk -D exp -t 2 -c 4 -d 30s -R 20 -L -s workloads/simple-detail.lua http://$IP
curl -s http://$IP/stats
```

Keep `-c` at or below the socket limit the ESP prints at boot.
Endpoints that need no script (`/`, `/ping`, `/cpu?iters=N`) can be targeted directly, e.g.
`./wrk2/wrk -D exp -t 2 -c 4 -d 30s -R 50 -L http://$IP/ping`.
