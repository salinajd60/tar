#include "somnia/crypto/crypto.h"
#include "somnia/lib/json_encoding.h"

namespace somnia::crypto {

KeyFile KeyFile::CreateFromFile(const std::string& file_path) {
  const std::string file_contents = ReadStringFile(file_path);
  KeyFile key_file;
  json::DeserialiseJSONChecked(file_contents, key_file);
  return key_file;
}

KeyFile KeyFile::CreateFromKeys(const PrivateKeys& keys) {
  KeyFile key_file;
  key_file.ecdsa_key = BytesToHex(keys.GetECDSAPrivateKey());
  key_file.bls_key = BytesToHex(keys.GetBLSPrivateKey());
  return key_file;
}

PrivateKeys KeyFile::GetPrivateKeys() const {
  return PrivateKeys::CreateFromKeys(HexToArray<bls::PrivateKey>(bls_key),
                                     HexToArray<ecdsa::PrivateKey>(ecdsa_key));
}

}  // namespace somnia::crypto
