---
title: Getting Started
description: Use the xyo-mir CLI to inspect a Scratch counter and check its intermediate representation.
---

With Rust and Cargo installed, open a terminal at the root of the xyo repository. You'll use the included counter project to see what happens when the green flag is clicked.

## Inspect the counter

```sh
cargo run -q -p xyo-mir -- lower packages/xyo-mir/examples/counter.native.sb3
```

The first run builds the CLI. The output starts with `module "counter.native" v2`. Look for `counter done` in the broadcast list, then scroll down to the scripts to see where the message is used.

## Check the MIR

```sh
cargo run -q -p xyo-mir -- verify packages/xyo-mir/examples/counter.native.sb3
```

You should see `ok: counter.native (2 targets)`. This confirms that the generated MIR passes the verifier. It doesn't run the project.

## Trace script dependencies

```sh
cargo run -q -p xyo-mir -- deps packages/xyo-mir/examples/counter.native.sb3
```

Find the script with `"kind": "green_flag"` in the JSON output. Compare its `reads` and `writes` with those of the other scripts to see which data they share.

Try the same commands with your own `.sb3` file by replacing the sample path.
