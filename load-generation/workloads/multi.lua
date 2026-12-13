-- Setup A (no load balancer): wrk2 thread i talks only to board NODES[i mod N],
-- through that board's port forward 127.0.0.1:(18000 + node). Every request uses one path.
-- Env (set by curve.sh):  WRK_NODES="1 2 3"   WRK_PATH="/"  (e.g. "/ping", "/cpu?iters=200")
-- Use with -t equal to the number of boards so each board gets an equal share of -R and -c.

local nodes = {}
for n in string.gmatch(os.getenv("WRK_NODES") or "1", "%d+") do
  nodes[#nodes + 1] = tonumber(n)
end
local path = os.getenv("WRK_PATH") or "/"
local next_thread = 0

function setup(thread)
  local node = nodes[(next_thread % #nodes) + 1]
  next_thread = next_thread + 1
  thread.addr = wrk.lookup("127.0.0.1", tostring(18000 + node))[1]
  thread:set("node", node)
end

function init(args)
  wrk.path = path
end
