# Cabinet

Cabinet is an append-only database that stores Somnia's contract bytecodes.

## Format Specification

Cabinet stores all contract codes in a contiguous byte array contained in a single file. 

A contract can be queried from a database via a `ContractKey` containing:

- `uint64_t offset`: the offset number of bytes from the start of the file to the start of the byte array.
- `uint64_t size`: the size of the contract byte array.

### Snapshot

The contents of the database file is written to the Somnia blob store whenever a snapshot is taken of the Execution world state, keyed by a 32-byte Blake3 hash of the database content at the time of the snapshot. 

The Cabinet hash is included as part of the Execution world state snapshot.
