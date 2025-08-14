# Somnia

Somnia is an EVM-based L1 blockchain, optimised for throughput.

## High level architecture

Somnia is separated into two parts:

* A data frontend
* An execution backend

The data frontend is responsible for publishing and reaching consensus on a globally
ordered stream of bytes, but does not care what those bytes represent.

The execution backend interprets those bytes as transaction data, executing EVM transactions
in order to modify the state of the world.

These systems are optimised largely independently, but if the execution backend is running slower
than the data frontend, the architecture will apply backpressure on the data frontend, slowing
it down.

## Data frontend

In Somnia, every validator publishes their own blockchain, their **data chain**. Every data
chain is completely independent, and each block in a data chain contains a blob of bytes.
Only the owning validator ever adds blocks to their data chain, and there is no safety mechanisms in place
to avoid them forking their data chain or proposing invalid blocks. In other words, the data chains
have no consensus mechanism at all.

Somnia then includes a **consensus chain**, with each consensus block including the current head of every
data chain. This chain uses a modified Hotstuff, and is a typical proof of stake consensus setup. The consensus
chain including the tip of each data chain then provides full security against validators forking their own
data chain.

This setup completely decouples the production and distribution of new data (advancements of
the data chains) with the consensus algorithm. It has a number of crucial benefits described below in
the Bandwidth section (e.g. streaming compression, symmetrical bandwidth) which let
this data frontend reach almost a gigabit per second of published transaction data.

A global order of bytes is then reached by interpreting all data chain blocks that a given consensus
block included, in a deterministic order.

### Bandwidth bottleneck

Even if you can execute millions of transactions per second, you need to
somehow get that data to each node. This presents a bandwidth challenge.
A standard Ethereum transaction is in the low hundreds of bytes, lets say
200 bytes. At 1 million transactions per second, that is 190MBytes/s, or
1.5Gbits/s. This is far far above what is viable for a decentralised network
of peers.

#### Streaming compression

However, there is a lot of redundant information in those bytes. The number of bits
theoretically required to send a piece of information is the logarithm of its probability
of occuring. In practice, the probability distribution of which account
is making a transaction, or which contract is being executed, or the arguments
to the method being called, is very sharp (often a power law), meaning that
a minority have a high probability of occuring. For example, if a particular contract was
being called by 10% of transactions, it's address can be encoded in
3.3 bits. That is a 48x compression ratio on the uncompressed 20 byte address.

This leads to the question of how can we effectively compress the transaction
data moving between nodes. There are broadly two forms of compression:

* Block compression
* Streaming compression

Block compression is given a single block of data, and compresses in a way
where the receiver only needs that block of data to decompress it. This is the
typical form of compression, such as zip or tar files. It is very convenient
because the compressor doesn't need to make assumptions about what other information
the client has, or the order that information was sent.

Streaming compression is able to assume that the sender and receiver both share
an identical history on the data that was compressed and decompressed, and it
uses this assumption to build a large amount of internal implicit information
which never needs to be sent over the wire. It can do things like say "use the
address from 3.456 megabytes ago". It achieves much better compression ratios
than block compression for this reason. The downside though, is that the sender
and receiver must share an identical stream of data, and the 'implicit' data
cannot be moved across machines or processes without using a lot of bandwidth,
meaning the same process must compress the full stream of data (there are ways
around this depending on the compression algorithm but it often requires a large
amount of CPU time).

This poses a problem for a blockchain, which typically has each block proposed
by a different machine. It forces blockchains to use block based compression, if
anything, significantly impacting the compression ratios that they can achieve.

Somnia has a consensus and data availability algorithm designed to support streaming
based compression. Each validator is responsible for publishing their own stream
of data, to their own blockchain (called a 'data chain'). Due to the same process
publishing this stream, this unlocks the ability for streaming compression.

#### Hashes and signatures

We have agreed that a lot of data in Ethereum transactions have a tight power law
distribution, making them very compressible. There are however two important
exceptions: hashes and signatures. By definition, these completely change with
a uniform distribution if any bit in the transaction is different, making them
completely uncompressable (no two executed Ethereum transactions are identical
due to nonces, that avoid replay attacks).

Transaction hashes are easy: they are again by definition reproducable based on
the transaction data itself, so they can simply not be sent (a receiving client
is required to recalculate them anyway).

Signatures are more challenging. They are required to be sent alongside each
transaction. Due to them being uncompressable, this would heavily limit the
compression ratios we are able to achieve on transaction data.

However, we can aggregate signatures if we use the BLS signature scheme. BLS
signatures can aggregate any number of BLS signatures into a single signature,
effectively achieving a constant size for any number of transaction signatures.

Somnia has an optional BLS signature aggregaton flow for both signature verification
speed (see below), but also crucially because they enable a far better compression ratio
for this reason.

#### Bandwidth symmetry

In a typical blockchain, one validator is responsible for proposing each block,
and therefore publishing the transaction data for that 'slot' of time to all
of its peers. If the blockchain throughput is X bytes per second, and there
are B blocks per second, and N peers, the leader must send `N * X / B`
bytes in `1 / B` seconds, requiring an upload speed of `N * X` bytes per second
(some blockchains will fan out in a tree architecture, which still requires the
branching factor multiplied by `X`).

In comparison, due to Somnia having all peers publish their own shard of data,
each peer is responsible for publishing `X / (N * B)` bytes in `1 / B` seconds,
requiring an upload speed of `X` bytes per second. They also need to download
everybody else's data for each block, requiring a download of `N * (X / N)` bytes
per second, which is just `X`.

Note that there is no less data being sent overall, but the bandwidth profile has been
amortised to be symmetrical across all peers at all times. No peer ever needs to upload
at a faster rate than the bandwidth of the blockchain itself, but they need to do
this constantly instead of only when they propose a block. This enables the overall
blockchain throughput to reach much closer to the bandwidth of the peers themselves.

## Execution backend

Each node then interprets the stream of bytes published by the data frontend as EVM transactions.
To reach Somnia's throughputs, this requires extremely fast EVM execution.

Somnia therefore includes its own EVM compiler, which statically analyses EVM code, significantly optimises
it, and compiles it to native x86. It can get close to the speed of equivalent handwritten C++ contracts.
Due to this speed, Somnia does not currently require parallel execution.

Somnia also includes its own database, built from the ground up to enable "deterministic performance", while
optimising for the number of cold cache lines read from DRAM. This leads to extremely fast database reads
(far outperforming RocksDB), with tight control over your in-memory working set cache.

This database, along with the native execution, enables Somnia to reach extreme speeds on a **single core**, avoiding
all the enormous overheads of parallel execution, and ensuring Somnia remains performant during
real load spikes, when the transactions are more likely to modify the same state.

Somnia then finally introduces an optional flow for user transaction signatures that are aggregated,
increasing the speed of signature verification by many orders of magnitude.

### Parallel execution?

A large number of modern blockchains have attempted to scale their execution using parallelism. This means they 
execute transactions which are unrelated, on different cores. This can work well when the transactions in a
block are unrelated, but breaks down when those transactions modify the same state.

The reality, however, is that load spikes mostly happen when there is some event which has caused the spike.
This implies a massive correlation between the transactions, not normally there in day to day execution.

For example:

* Ethereum's biggest load spike was the Otherside mint. When this happened, the vast majority of all transactions
  in each block where all modifying the same state (as they were minting Otherdeeds). Parallel execution would not
  have worked here.
* A DEX will contain trading on many unrelated asset pairs throughout each day, but their real load spikes will come
  from avalanched volatility on a specific asset pair. These trades will all modify the same state, meaning parallel
  execution would not have helped.

In other words, **parallel execution breaks down exactly when you need it**.

This observation is the reason Somnia has opted to **make a single core go extremely fast, instead of relying on
parallel execution**.

So how does Somnia make a single core go this fast?

### EVM compilation

Somnia executes EVM transactions. It scales by reaching a very high single core speed,
instead of attempting to parallelise over multiple cores.

The EVM is a relatively simple stack based architecture. Due to the implicit
stack, stack based bytecodes are often naturally smaller in size than
register based bytecode, but they contain a lot of redundant operations.

There are broadly two ways to execute a VM's bytecode, interpreted, or
native (which itself can be split into JIT or standard compilation). The
former effectively simulates the VM itself in software, while the latter
translates the bytecode to native instructions, which your CPU then executes
directly.

Ethereum, and most EVM blockchains, run an interpreted VM to execute EVM
bytecode. This is often a relatively naive implementation which keeps its
own stack, loops through each operation, and looks up the functionality
of each operation in a lookup table. This is very slow compared to native execution.

Further, Solidity and other Ethereum compilers often optimise for bytecode
size over gas, for example they will include code to generate large constants
instead of including them inline. This ends up including a large amount of runtime
computation which can actually be statically resolved at compile time.

To exploit these redundencies, Somnia includes its own EVM compiler, which
translates EVM bytecode to x86. This approaches near native speed (native speed being
the equivalent functionality handwritten in C++). In benchmarks, this
can execute ERC-20 transfers in hundreds of nanoseconds, achieving millions
of tps on a single core.

#### Hardware level parallelism

As mentioned above, "parallel execution", attempting to run unrelated transactions on different
cores, breaks down when you need it the most, because it cannot handle correlated transactions
which are much more common during load spikes. This type of parallelism is also known as
"software parallelism".

For this reason, Somnia does not attempt to parallelise unrelated transactions. It does however,
enable the CPU to _hardware parallelise_ each individual transaction.

This harnesses the single core parallelism available in modern CPUs to speed up every individual
transaction, meaning this technique also works for transactions which modify the same state, helping
during the load spikes as well.

So what is hardware level parallelism?

Modern CPU cores give the appearence that they execute assembly instructions in order,
implementing control flow primitives by jumping around the assembly.

The reality is that they are actually executing these instructions completely out
of order, and often in parallel with each other. For example, when reading a value
from memory, the CPU will run ahead and work on future computation while it is waiting
for the result. This is all completely invisible to the developer.

This can cause massive speedups. Consider the case of an ERC-20 token swap. The program at
a high level completes the following steps in the first half of it's execution:

1. Hash the sender account.
2. Lookup the sender balance using this hash.
3. Hash the receiver account.
4. Lookup the receiver balance using this hash.
5. ...

Let's say the speed to hash an account is 150ns, and the speed to lookup the sender balance
is 100ns (a single RAM read).

If the CPU ran these steps in serial, this would take `150 + 100 + 150 + 100 = 500ns`.

However, in practice, if these steps are compiled to native code, your CPU hardware would execute
`1` and `2` completely in parallel to `3` and `4`, causing the execution speed to be `250ns`,
double the speed.

The problem is, **intepreting the EVM stops your CPU core being able to execute assembly in parallel**.
To really harness the available silicon in your CPU, you need to be executing native assembly for this reason.
Somnia's compiler and database is built to enable _hardware level parallelism_ of smart contracts.

### Somnia's `IceDb`

Somnia also includes its own database, called `IceDb`. It has three key properties:

1. Deterministic performance
2. In-memory cache with read promotions
3. Built in snapshotting

#### Deterministic performance

Most blockchains use an embedded database like LevelsDB or RocksDB. These databases are often
optimised for write throughput, and eventually flush all written data to disk in order to maintain
a steady RAM load.

This means that reads from these databases can either hit RAM, or hit many different places on disk.
The latency difference depending on where the value is stored is enormous, differing by up to 1000x.

So how much gas should a user be charged for a read? Should we assume the worst case that every read
hits disk multiple times? Or should we assume some amount will hit memory? The former drastically limits the speed
of your blockchain, and the latter allows an attacker to critically slow down your chain.

Could we time the read on each node, and charge the user based on how long the request took? Unfortunately
not, as this would not be deterministic across nodes (LevelsDB, RocksDB etc make no attempt to store
data in deterministic places), and we can therefore not change the gas based on this information.

Somnia's IceDb has been built from the ground up to have fully deterministic performance. Every read and write to IceDb
returns the result, but also a "performance report". This report details exactly how many cold cache lines
were read from RAM, and exactly how many disk pages were read from the SSD.

Due to this information being deterministic, we can then charge the user based on the actual load they
put on the system. Reads that accessed frequent data (and therefore hit RAM) use less gas, and we
can then fit more into the block.

#### In-memory cache with read promotions

As mentioned above, databases that persist to the disk often have an in-memory cache which attempts to store
frequently accessed data in RAM, to serve frequent data with a much lower latency.

Databases such as LevelsDB or RocksDB often have two separate forms of in-memory caching:

1. The write path. Recent writes are stored in memory, and further writes to the same values are simply
   overridden in memory.

2. The read path. Individual values that have been recently _written_ will be in the cache, but values that have
   been recently _read_ will only be in the cache if the entire block that they were written in is also
   bought into cache.

This makes in-memory caching for frequently _read_ values extremely inneficient. Somnia's IceDb uses a
dedicated LRU cache for all frequently _read_ or _written_ values, not at the block granularity. If a value
leaves the cache and is later read or written to, it will be promoted back into the cache. We use hardware
inspired LRU algorithms alongside a custom map implementation to read from this cache with a single cold RAM read on average
(far exceeding the performance of even in-memory RocksDB).

This value-granular LRU cache is able to consume the majority of the nodes available RAM (which is 192GB on
current node requirements).

#### Built in snapshotting

Blockchains require all nodes to periodically agree exactly on which state is in the blockchain after a given block.

Most blockchains use a data structure such as a Merkle tree to retrieve a single state hash which encapsulates
all of the data in the blockchain. Merkle trees allow this hash to be updated with every write with reasonable
performance, while allowing proofs of a particular piece of state to be generated for parties without access to the database.

Most blockchains then store each node in this Merkle tree as standard keys into their database. This makes reads or writes from
this tree very expensive, as every single node can result in massive latencies from these embedded databases.

The reality, however, is the data structure that these databases use under the hood (a log structured merge tree)
already lends itself to a tree formation, with vast sections stored immutably on disk. IceDb utilises this underlying
immutable structure to support first class state snapshots, without needing the user space execution engine
to store a Merkle tree using the databases' key value abstraction.

This massively accelerates the performance of `IceDb`, and reduces the amount of overhead for each value.
