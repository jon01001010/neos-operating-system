# Cas9 — protocol (v2)

This supersedes the convention-only Cas9 v1. The annotation system
graduates from "tools agree by reading documentation" to "tools agree
by consulting a registry that lives in the pipeline."

The convention from v1 still applies. This document describes the
*protocol* that keeps the convention enforced as the system grows.

## What changed

**v1**: Cas9 was a documentation convention. Tools emitted `// @flag detail`
lines following CAS9.md. Drift was possible — typos, namespace overlap,
flags that nobody consumed, flags emitted by translators not listed
anywhere.

**v2**: Cas9 is a registry-driven protocol. The registry file
`cas9-registry.json` lives next to the translators. Every tool that
emits or consumes Cas9 annotations reads the registry. New flags are
added by writeback (in dev mode) or by explicit edit (in strict mode).
The registry is the single source of truth. Drift is detectable and
removable.

CAS9.md (v1) is still useful as the human-readable explanation of
*why* and *when*. cas9-registry.json is the machine-readable record
of *what*.

## The registry file

`cas9-registry.json` lives in the pipeline directory alongside
translators and backends. Its shape:

```json
{
  "version": "2.0",
  "updated": "<ISO-8601 timestamp of last modification>",
  "namespaces": {
    "<namespace-name>": {
      "owner": "<tool that owns this namespace>",
      "description": "<one sentence>",
      "status": "active" | "reserved" | "deprecated"
    }
  },
  "flags": {
    "@<flag-name>": {
      "category": "origin" | "control-flow" | "semantics" | "types" | "backend",
      "namespace": "<namespace-name>",
      "detail-format": "none" | "string" | "number" | "enum" |
                       "function-name" | "var-name" | "type-list" |
                       "position" | "free",
      "detail-values": ["..."],          // present when format is "enum"
      "detail-required": true | false,
      "meaning": "<one sentence>",
      "introduced-by": "<tool>",
      "introduced-at": "<ISO-8601 date>",
      "consumed-by": ["<tool>", "<tool>", ...],
      "examples": ["// @flag detail", ...]
    }
  }
}
```

Every flag entry is self-describing. Tools can validate emissions
without reading prose docs. Auditors can answer "what flags exist?"
"who emits them?" "who consumes them?" by querying one file.

## The protocol

Tools interact with the registry through three operations:
**validate**, **register**, and **survey**.

### Validate (every emission)

Before a translator emits a Cas9 annotation, it validates against
the registry:

```
function emitCas9(flag, detail) {
  const entry = registry.flags[flag];

  if (!entry) {
    if (mode === 'strict') {
      throw new Error(`Unknown Cas9 flag: ${flag}. Add to cas9-registry.json.`);
    } else if (mode === 'dev') {
      autoRegister(flag, detail);  // see "Register" below
    }
  } else {
    validateDetail(flag, detail, entry);
  }

  emit(`  // ${flag}${detail ? ' ' + detail : ''}\n`);
}
```

Detail validation depends on the format:
- `none`: detail must be empty
- `string`, `free`: any non-empty string
- `number`: must parse as integer
- `enum`: must be in `detail-values`
- `function-name`, `var-name`: must match identifier regex
- `type-list`: comma- or space-separated type names
- `position`: matches `<line>` or `<line>:<col>`

A tool that disables validation (`mode === 'off'`) is acceptable for
hot paths but should be the exception, not the default. The cost of
validation is one hashtable lookup per emission — negligible against
parsing or codegen cost.

### Register (new flag, dev mode)

When a translator wants to emit a flag that isn't in the registry,
**dev mode** auto-registers it with placeholder values:

```json
{
  "@new-flag": {
    "category": "TODO",
    "namespace": "TODO",
    "detail-format": "string",
    "detail-required": false,
    "meaning": "TODO: written on first emit by <tool>, please fill in",
    "introduced-by": "<tool>",
    "introduced-at": "<today>",
    "consumed-by": [],
    "examples": ["// @new-flag <detail-actually-emitted>"]
  }
}
```

The translator emits a warning to stderr:

```
cas9: auto-registered new flag '@new-flag' with TODO placeholders.
      Please fill in cas9-registry.json before commit.
```

This pattern lets new flags emerge during development without
constant manual registry edits, while creating obvious TODOs that
must be cleaned up before the change ships. CI can fail builds when
TODOs are present (a `cas9-survey.js --check-todos` check).

**Strict mode** instead refuses unknown flags entirely. Production
builds, release pipelines, and other "no surprises" contexts use
strict mode. The translator fails with a clear error pointing the
developer at the registry.

### Survey (audit and maintenance)

Any tool can query the registry. A small utility, `cas9-survey.js`,
provides common queries:

```
$ cas9-survey list                    # list all flags
$ cas9-survey list --namespace js     # list flags in a namespace
$ cas9-survey orphans                 # flags with empty consumed-by
$ cas9-survey unknown                 # flags emitted but unregistered (drift)
$ cas9-survey todos                   # flags with TODO placeholders
$ cas9-survey by-tool wasm2c2nb       # what does this tool emit?
$ cas9-survey check                   # full health check (returns nonzero on issues)
```

These queries make the registry useful as more than a passive record.
"Who's using `@compound`?" is a 100ms query, not a grep across the
codebase.

## Tool integration patterns

### For translators (emitters)

A translator imports a tiny `cas9.js` library at the top:

```javascript
const cas9 = require('./cas9');
cas9.loadRegistry(__dirname + '/cas9-registry.json');
cas9.setMode(process.env.CAS9_MODE || 'dev');
cas9.declareEmitter('wasm2c2nb');
```

Then `cas9.emit(flag, detail)` replaces the existing `emitFlag(...)`
calls. The library handles validation, auto-registration, and writes
to the registry on shutdown if anything was added in dev mode.

### For backends (consumers)

A backend declares which flags it actually reads:

```javascript
const cas9 = require('./cas9');
cas9.loadRegistry(__dirname + '/cas9-registry.json');
cas9.declareConsumer('nb2c', [
  '@call', '@loop', '@branch', '@compound',
  '@source-lang', '@source-file'
]);
```

The library updates the registry's `consumed-by` lists. After running
once, the registry knows nb2c consumes those flags. The next survey
will reflect it.

When parsing NB and finding annotations:

```javascript
const flags = cas9.parseLine(line);
if (flags['@loop'] === 'while') {
  emit('while ');
} else if (flags['@loop'] === 'for') {
  emit('for ');
}
// unknown @loop values silently produce a generic loop — degradation
// is graceful, never an error
```

### For the cas9 library itself

Single-file JS, no dependencies, ~200 lines:

```
cas9.js
  loadRegistry(path)              → reads JSON, validates structure
  setMode('strict'|'dev'|'off')   → controls validation behavior
  declareEmitter(toolName)        → registers this tool as a producer
  declareConsumer(tool, flags)    → registers this tool as a consumer of given flags
  emit(flag, detail)              → validates, formats, returns the // line
  parseLine(line)                 → extracts {flag: detail} from a NB source line
  saveRegistry()                  → writes back if mutated, called on shutdown
```

A Python or C version of the same library covers translators in
those languages. The protocol is language-neutral; the file format
is JSON which everyone reads.

## Modes summary

| Mode    | Unknown flags                | Use case                |
|---------|------------------------------|-------------------------|
| strict  | error and abort              | production builds, CI   |
| dev     | auto-register with TODOs     | active development      |
| off     | emit verbatim, no validation | hot paths, debug builds |

Default is `dev` for interactive use, `strict` for CI. Set via
`CAS9_MODE` environment variable or programmatic `setMode()` call.

## Compatibility with v1

A NB file produced by a v1 translator (no registry, ad-hoc emissions)
is still valid v2 input. Backends ignore unknown flags per the v1
rule, which v2 preserves.

A v2 translator's output is identical to v1 output for known flags —
the wire format hasn't changed, only the discipline around it. Old
backends keep working.

The migration path is incremental:
1. Drop in `cas9-registry.json` and `cas9.js` (no behavior change)
2. Update one translator at a time to use the library
3. Run `cas9-survey check` to find drift
4. Fix drift by either adding flags to the registry or fixing
   typos in translators
5. Switch CI to strict mode once survey is clean

No big-bang migration required. v1 and v2 coexist during the
transition.

## What this gains us

**Single source of truth.** No more "the doc says X but the code
emits Y." The registry is both the spec and the validator.

**Drift detection.** `cas9-survey unknown` finds typos and
unauthorized flag invention. `cas9-survey orphans` finds flags
nobody reads.

**Onboarding new translators.** A `lua2nb` developer reads the
registry to learn what to emit. They auto-register Lua-specific
flags during development. The registry grows with the language
support.

**AI-friendly contracts.** An AI helping write a new translator
reads `cas9-registry.json` programmatically. It can suggest
existing flags before inventing new ones. The registry is the
prompt context that keeps composition consistent.

**Forward compatibility.** Adding new flags doesn't break old
backends (they ignore unknowns). Removing flags is a deprecation
process visible in the registry. Renaming flags is a registry
migration that tools can do mechanically.

**Cross-language tooling.** A Python translator and a JS translator
both consult the same JSON. The protocol is language-neutral; only
the library wrappers are per-language.

## What this doesn't try to do

It doesn't make Cas9 mandatory. NB code without annotations still
runs. Tools that don't care about provenance ignore the system
entirely. Cas9 is opt-in for both producers and consumers.

It doesn't enforce semantics. A translator can lie — register a
flag as `@call` and emit it on a non-call instruction. The protocol
catches typos and drift, not semantic correctness. That's a separate
problem that Cas9 doesn't try to solve.

It doesn't version individual flags. If `@loop`'s meaning needs to
change, you add a new flag (`@loop2` or move to a namespaced
`@control-loop`) rather than mutating the existing one. Old NB
files keep their old meaning. The registry's `version` field bumps
only on protocol-level changes.

It doesn't replace human review. The registry catches mechanical
problems (typos, missing entries, drift). Whether `@compound` is
the right name for compound assignments is still a judgment call
made by humans editing the registry.

## File layout

```
pipeline/
  cas9-registry.json       ← the registry (the truth)
  cas9.js                  ← the JS library translators import
  cas9-survey.js           ← the audit utility
  CAS9.md                  ← the v1 convention doc (still useful)
  CAS9-PROTOCOL.md         ← this document
  c2nb-v9.js               ← uses cas9.js
  java2nb.js               ← uses cas9.js
  py2nb.js                 ← uses cas9.js
  wasm2c2nb.js             ← uses cas9.js
  arm2nb.js                ← uses cas9.js
  nb2c.js                  ← uses cas9.js (consumer side)
  nb2arm.js                ← uses cas9.js
  nb2verilog.js            ← uses cas9.js
```

## The maintenance loop

Day-to-day:
1. Translator developer adds a feature, emits a new flag
2. Dev mode auto-registers with TODO meaning
3. Developer fills in meaning + examples before commit
4. PR review checks the registry diff
5. CI runs `cas9-survey check`, fails if TODOs remain
6. Merge

Periodically (monthly or on releases):
1. Run `cas9-survey orphans` — find flags nobody consumes
2. Run `cas9-survey unknown` — find drift
3. Triage: implement consumers, remove dead flags, fix drift
4. Update `version` if protocol changes, bump `updated` always

The system is designed to be cheap to maintain when used regularly
and to surface its own neglect when it isn't. A registry full of
TODOs is itself a signal.

## The deeper point

The Cas9 protocol turns a soft convention into a hard contract
without losing flexibility. Conventions drift because nothing checks
them; contracts hold because something does. The registry is that
something.

It also makes the pipeline **legible**. Right now, "what does this
NB instruction stream tell me about its origin" requires reading
multiple translator sources to know what flags they might emit.
With the registry, it's a single JSON file. The pipeline becomes
self-describing.

That property compounds as the pipeline grows. With 5 translators,
you can keep their conventions in your head. With 20, you can't —
you need a registry, and you'll wish you'd built one earlier.
Building it now, when there are 5, is the cheap version.
