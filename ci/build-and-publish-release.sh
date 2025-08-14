#!/usr/bin/env bash

set -eoux pipefail

cd "$(dirname "$0")/.."
source "ci/includes/common.sh"

# Load or create the build version.
BUILD_CONFIG=${SOMNIA_BUILD_CONFIG:-release}
BUILD_VERSION=${1:-"$(createBuildVersion)-${BUILD_CONFIG:-}"}

# Build the release binary.
bazel build \
  --config $BUILD_CONFIG \
  --define SOMNIA_BUILD_VERSION=$BUILD_VERSION \
  //somnia

# Function to calculate SHA256 hash and save it
calculate_hash() {
  local binary_path="$1"
  local hash_path="${binary_path}.sha256"
  local binary_name=$(basename "$binary_path")
  
  echo "Calculating SHA256 hash for: $binary_path"
  local hash_value=$(sha256sum "$binary_path" | cut -d' ' -f1)
  echo "$hash_value $binary_name" > "$hash_path"

  echo "SHA256 hash: $hash_value"
  echo "Hash saved to: $hash_path"
  
  # Also save just the hash value to a standard location for GitHub Actions to pick up
  echo "$hash_value" > "binary.sha256"
}

# Function to setup GPG and sign the binary
sign_binary() {
  local binary_path="$1"
  local signature_path="${binary_path}.sig"
  
  if [ -z "${BUILD_SIGNING_KEY_BASE64:-}" ]; then
    echo "Warning: BUILD_SIGNING_KEY_BASE64 not provided, skipping binary signing"
    return 0
  fi
  
  echo "Setting up GPG for signing..."
  
  # Create a temporary GPG home directory
  export GNUPGHOME=$(mktemp -d)
  
  # Import the private key
  echo "$BUILD_SIGNING_KEY_BASE64" | base64 -d | gpg --batch --import
  
  # List imported keys for verification
  gpg --list-secret-keys
  
  # Sign the binary with detached signature
  echo "Signing binary: $binary_path"
  gpg --batch --yes --detach-sign --armor --output "$signature_path" "$binary_path"
  
  # Verify the signature
  echo "Verifying signature..."
  gpg --verify "$signature_path" "$binary_path"
  
  echo "Binary signed successfully: $signature_path"
  
  # Clean up GPG home directory
  rm -rf "$GNUPGHOME"
}

if [ -z "${BUILD_NO_PUBLISH:-}" ]; then
  # Calculate hash before signing and uploading
  calculate_hash "bazel-bin/somnia/somnia"
  
  # Sign the binary before uploading
  sign_binary "bazel-bin/somnia/somnia"
  
  # Upload the binary to the release bucket, refusing to overwrite what is there.
  gcloud storage cp --no-clobber bazel-bin/somnia/somnia gs://somnia-releases/binaries/$BUILD_VERSION
  
  # Upload the hash file
  if [ -f "bazel-bin/somnia/somnia.sha256" ]; then
    echo "Uploading SHA256 hash..."
    gcloud storage cp --no-clobber bazel-bin/somnia/somnia.sha256 gs://somnia-releases/binaries/$BUILD_VERSION.sha256
    echo "Hash uploaded: gs://somnia-releases/binaries/$BUILD_VERSION.sha256"
  fi
  
  # Upload the signature if it exists
  if [ -f "bazel-bin/somnia/somnia.sig" ]; then
    echo "Uploading signature..."
    gcloud storage cp --no-clobber bazel-bin/somnia/somnia.sig gs://somnia-releases/binaries/$BUILD_VERSION.sig
    echo "Signature uploaded: gs://somnia-releases/binaries/$BUILD_VERSION.sig"
  fi

  echo "Released $BUILD_VERSION"
  echo "Download binary: \"gcloud storage cp gs://somnia-releases/binaries/$BUILD_VERSION somnia\""
  echo "Download hash: \"gcloud storage cp gs://somnia-releases/binaries/$BUILD_VERSION.sha256 somnia.sha256\""
  echo "Download signature: \"gcloud storage cp gs://somnia-releases/binaries/$BUILD_VERSION.sig somnia.sig\""
else
  cp bazel-bin/somnia/somnia somnia-bin
  
  # Calculate hash and sign the binary even in no-publish mode
  calculate_hash "somnia-bin"
  sign_binary "somnia-bin"
fi
