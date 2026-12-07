Done: addTextureMips + uploadMips in render.cone, tests/mipsprebuilt.cone(+.out "7 checks passed", unverified run), probe tests/zztiming.cone (DELETE before PR).
Timed run requested via timed-request.json (build/timed3003.ps1); output has median us for addLinearTexture / addTextureMips / buildMipsCut (printed as failed expectInt, value is the number).
Left: read timing, delete probe, rerun congo test render + dependents, pegasus-check.ps1, merge master, PR (body lists addTextureMips for design chat).
