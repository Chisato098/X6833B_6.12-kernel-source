Remaining17 build-first workflow
================================

The owner's current request is to build the17 candidates first, then test them
together and fix failures individually. ``build-remaining-batch.py`` does only
the compilation step. It does not load modules, modify a phone stage, rebuild a
kernel, change protection settings, create a flash package or upload a release.

Run through the lab tool wrapper with a NEW output label, for example::

  ./tool python3 "$SRC/x6833b/build-remaining-batch.py" recovery-remaining17-build-v5 \
    --workers 2 --jobs 2 --gendwarfksyms \
    "$LAB/work/matching-host-tools-v2/gendwarfksyms"

The prepared kernel, BSP providers and pinned LLVM/kernel-build-tools must
already be present. The coordinator delegates to build-recovery-local.py,
which checks the genuine imported-symbol CRC closure, including support
providers. There is no modpost-error bypass or symbol/vermagic patching.
The actual vendor SiP header supplies GPUEB's secure-call ID before the upstream
header sharing its include guard; no secure call is disabled or invented.

Every one of the17 names in REMAINING-PORTS.rst receives a result row. Missing
implementations remain explicit failures, not renamed components or empty
modules. The script exits nonzero until all17 compile. ``result.json`` records
sources, output/log hashes, provider build receipts, references and outstanding
integration. The owner's pinned stock aging module is needed solely to extract
its numerical calibration table into that new output directory.

Batch-v4:9 compiled candidates,0 compiler/link failures,8 implementations still
missing. Fingerprint-v2 and RS4 RFC are reference-only, not equivalent stock
ports. Aging still lacks real charger/gauge registration. Expanded-key has no
production DT binding or runtime validation. No compiled candidate is promoted
to a finished port or eligible for automatic staging merely by this result.

The baseline Image/configuration/symbol-version hashes are checked unchanged.
The existing E3.1 image pair and rollback package remain untouched. Combined
runtime/integration tests and any flash package are later, separate gates.
