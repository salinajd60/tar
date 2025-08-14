#include "genesis_state.h"
#include "somnia/lib/address.h"
#include "somnia/lib/common_basic.h"
#include "somnia/lib/compression.h"

namespace somnia {

void GenesisState::AddAccount(const std::string& ecdsa_private_key,
                              const std::string& bls_private_key) {
  auto ecdsa_key = HexToArray<ecdsa::PrivateKey>(ecdsa_private_key);
  auto bls_key = HexToArray<bls::PrivateKey>(bls_private_key);
  auto private_keys = crypto::PrivateKeys::CreateFromKeys(bls_key, ecdsa_key);
  accounts[private_keys.GetAddress()].balance = uint256(1) << 200;
}

void GenesisState::AddHardcodedAccounts() {
  // This adds 10 hardcoded accounts, this will be eventually removed.
  AddAccount("0x55383fcc714e49b52290338a6b6714c7431904f9f227ae3291a1322f6e0bfa0b",
             "0x4c83fb9f5b86d37c9978ecf03aa78f3c46eb0704b361f0094d03a1e4329b3e27");
  AddAccount("0x3ed55191480f19d247f27ea5ab2e4645ce95454a53b1cbc96fb074b125eff2af",
             "0x40f3b53041b1f5785cce78b871e28785c5ccc3d4d8c24a381b799e63b4d6f5bc");
  AddAccount("0xc4f918ae782827577d46544d1d24c103e6f27b21377008853d413873622d3a83",
             "0x5e211e510a0904c1269ff39547edacfc670b770ed99c5a2240a3cf977a6a4a21");
  AddAccount("0x93bf62ad1d86534e59d715010ae47abc07e000b9a3a98a786343df65a55b4f14",
             "0x1ed61057881713cd0654ef9a154f22358de1777dd16b8d661110ef4f9ab9a525");
  AddAccount("0x04e7a4644ee2046e9ff6a382cc2787769aa972fdf3cb368181e51aca6f8f4004",
             "0x1ae32d52223596635c34f3ef8dde3833d5a39fbe162405d07bf967fcecd77796");
  AddAccount("0xbbac336838dd5b767c08f4f4ab59bb5ffcee5ab4b0e6ed1720a7fa981cb91ad3",
             "0x3c871725afb5800e92bf675027527de58b9ab4ea70ca16db2f5044c6269dd117");
  AddAccount("0x732bd85f802ae6d8e5ee40a7e3c3cd73763d2ae736eb9d609f5c28d702f0e84f",
             "0x50b5388b1ce3e274debfa4400e5e771f4bcde8c3c2122e201989823c9c632e92");
  AddAccount("0x7ddcbce86cfe6cd36c11120aec9f61043b8a1093a4e7234edc4bb78f0903696c",
             "0x11ad7c654caa5452865d5cd7a24bf85272123d78fcbe8f56bf69d9f59947b430");
  AddAccount("0x62b7fb83210f849fd6aadd40653871bc5d99840df5e1947a982cecb6c66fb515",
             "0x0c3654a3029929ee025f10c478e3d7502a2e67a97da0a1b44743a9d9a6a91560");
  AddAccount("0x141dc910451194b26b1111c8df593ac2c6561167f721a5adca964a8cb2e09d21",
             "0x4e11c3f01e6b1dcc9b947c366ca1fc10a49e115a361fb12343ea31634b8b5d55");
}

}  // namespace somnia