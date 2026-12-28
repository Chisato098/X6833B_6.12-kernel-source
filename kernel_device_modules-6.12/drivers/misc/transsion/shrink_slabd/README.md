# Unvalidated shrink_slabd port checkpoint

This source is **not built by the X6833B board target** and is explicitly held
out of `stage-android.py`. It is not part of any published BSP or recovery image.
Do not load it on a phone or describe it as a completed stock-module replacement.

The draft uses the 6.12 slab-bypass hook, one freezable reclaim worker, pinned
memcg references and synchronous fallback while busy/stopping. Direct reclaim
is intentionally never bypassed. It retains the stock cloud setting
`1003000014` / `kswapd_shrink`, through the source-built tranlog provider.

Before enabling it:

* Build with the matching kernel and verify imported CRCs/provider closure.
* Test accepted work, busy fallback, and direct-reclaim/non-recursion behavior.
* Test memcg offlining/refcounts, NUMA and original allocation-mask semantics.
* Review configuration update races and freezer/stop behavior.
* Exercise pending/running-work teardown, failure unwinds and repeated reloads.
* Keep QEMU-only tests and production load lists separate.
