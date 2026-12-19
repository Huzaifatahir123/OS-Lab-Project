# Rate Shield
The per-IP table and costs are declared in common.h. Member 1 creates the mapping in module1-242821/rate_limiter.c and checks the request path in acceptor.c. Member 3 supplies mws_rate_limiter_consume in module3-242689/rate_limit.c and persists state through cache_persist.c. CGI requests use the five-token constant before dispatch. See graphs/bench.c for a deterministic, offline test of the same consumption function.

Use the Rate Shield panel on loopback. Keep it open during lockdown. The dashboard polls remain available even while static requests are blocked. Restore the slider, disable lockdown and unban the loopback address after testing.
