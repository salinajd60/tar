# Smash

Somnia has developed a custom serialisation and deserialisation format, which it uses
for node communication, as well as "native mode" transactions.

Smash is:

1. **Extremely fast**: Due to Smash's encoded format, encoders and decoders are able to calculate
   full headers at _compile time_, allowing Smash to achieve serialisation and deserialisation speeds
   comparable with normal memory accesses.

2. **Backwards and forwards compatible**: Smash is able to support adding or removing properties to
   user-defined types, while still allowing an older decoder to understand a newer version of the type, or a newer
   decoder to understand an older version of the type. This is crucial to allow Smash to be used for
   historical state, as well as to allow nodes not to have to have exactly matching Somnia versions.

3. **Space efficient**: Smash adds very minimal overhead in terms of encoded bytes, while still supporting
   backwards and forwards compatibility. It adds a single bit for each property which has ever been added
   to a type, as well as an average of one byte for the encoded length of the type.

4. **Partially canonical**: Some Smash types are defined to be canonical. An encoder
   can enforce the use of these types to allow canonical serialisation and deserialisation for a type.

A high performance smash encoder and decoder, used by Somnia, for C++ can be found in `somnia/smash`.

## Format specification

Somnia has multiple different native types, as well as the ability to add user-defined types.

### User-defined types (property sets)

Smash calls a user-defined type a "property set". This represents the fact that they are encoded as a set of
properties, with no additional metadata about the type included.

A Smash property set is designed to be forwards and backwards compatible. Properties can be added or removed
from a property set as the version of a type evolves, and all versions of the type will still be compatible with
all versions of the decoder.

A Smash property set contains an ordered list of properties, some of which may be "tombstones". When a property is
added to a type, the property must be added to the end of this list. When a property is removed, a tombstone is placed
at the position of the removed property. The type of a property cannot be changed (this can be achieved by removing the
property, and adding a new property).

Smash property sets are not canonical.

The encoded format makes use of "packed integers", which are described first:

#### Packed integers

A packed integer will use only the bytes required to represent an integer value. If the integer makes use of
`n` bits, the packed integer will have an encoded size of `(n + 7 - 1) / 7` bytes. In other words, every chunk of
seven bits in the integer uses one encoded byte. This is similar to `varints`, but smash packed integers are encoded
differently.

If we define the number of "chunks", `c`, used by an integer, to be `(n + 7 - 1) / 7`, where `n` is the number of bits
required to represent the integer, then the packed integer is encoded (from least significant to most significatnt)
as `c - 1` zero bits, followed by one `1` bit, followed by the integer data itself. This "packed" representation is
then encoded in little-endian, using `c` bytes.

For example, if an integer, using three chunks, was bits `xxxxxxxyyyyyyyzzzzzzz`, it's "packed integer" would
be `xxxxxxxyyyyyyyzzzzzzz1000`, and it would therefore be encoded as `zzzzz100 yyyyyyzz xxxxxxxy`.

An integer using bits `xxxxxxx` would have a packed integer of `xxxxxxx1`, and would be encoded as `xxxxxxx1`.

#### Property set header

An encoded property set starts with the "property set header", followed by each of the non-tombstoned encoded properties,
with no metadata in between them.

The property set header is two consecutive packed integers:

1. The properties bitset: this is an integer with a `1` at the position of each present (non tombstoned) property which
   is encoded (i.e. the non-tombstoned properties in the encoder's version of this property set).
2. The encoded properties size in bytes: this is the number of bytes used to encode all properties in the property
   set. This let's a decoder skip past the end of the property set if it encoded properties that the decoder does not
   know about.

### Integer types

Smash encodes integers using the full bit-width of the integer, in little-endian format. This is the
exact memory layout that this integer would be, in a C program, on a little-endian machine. Integers are canonical.

### Boolean

Smash encodes a boolean as a single byte 0 or 1. Any other value must fail decoding. Booleans are canonical.

### Floating point types

Smash encodes single and double precision floating point numbers using IEEE-754 format. Floating points are
not canonical.

### Optionals

An optional is either empty, or contains a value of some "inner type". Optionals are encoded as a
single "marker" byte, which is zero if the optional is empty, and one if the optional is full.
If the optional is full, the encoded inner type of the optional follows the marker byte. Optionals are
canonical if their inner type is canonical.

### Tuples

A tuple is a fixed list of elements, each one potentially being different types. Tuples are encoded
as directly consecutive elements, one after the other, with no additional information. The encoded
size of a tuple is therefore the sum of the encoded sizes of the tuple's values. Tuples are canonical
if all of their inner types are canonical.

### Dynamic collections

A dynamic collection is a dynamic number of elements, all of which are the same type, `T`. Dynamic collections
are encoded with a 32-bit unsigned number of elements, followed by the elements themselves encoded, one after the
other.

#### Vectors

A vector of inner type `T` is a dynamic collection of type `T`. Vectors are canonical if `T` is canonical.

#### Sets

A set of inner type `T` is a dynamic collection of type `T`. Ordered sets are canonical if `T` is canonical.
Sets are never canonical.

#### Maps

A map with key type `K` and value type `V` is a dynamic collection of type `tuple(K, V)`. Ordered maps are
canonical if `K` and `V` are canonical. Maps are never canonical.

#### Strings

A string is a dynamic collection of bytes, the string encoding is up to the application. Strings are canonical.

### Fixed arrays

A fixed array is a fixed number of elements, all of the same type. It is encoded as a tuple of the fixed
number of elements. For example, a fixed array of three strings is encoded as `tuple(string, string, string)`.

### Tagged variants

A tagged variant is a variant type, which holds exactly one of a set of inner types, or a dedicated
type representing a "missing value". Each possible inner type is associated with a unique `tag`,
which is a value between 0 and 255 inclusive. The tags must be unique across all versions of this 
tagged variant.

Tagged variants are encoded by the single-byte `tag`, followed by the encoded inner type which
matches that tag.

If a decoder sees a tag which is not present on the decoder's version of the tagged variant, it
sets the value to the dedicated type representing a `missing value`. This means that the encoder was using
a different version of the tagged variant to the decoder. In this case, the application must then choose
how it should deal with a missing value (for example, if used for a message type, it may drop the message).

Tagged variants are not canonical.

### Bitsets

A bitset can contain a dynamic number of bits, packed into 64-bit words. A bitset is encoded
as an unsigned 32-bit integer representing the number of bits, followed by the 64-bit words required
to represent the number of bits. Bitsets are not canonical.

If the number of bits is `c`, there would be `(c + 64 - 1) / 64` 64-bit words.

### Enums

Enums are not natively supported. They must be encoded and decoded as integers, and the application
can decide how to interpret missing values.
