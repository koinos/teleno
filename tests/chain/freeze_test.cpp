#include <koinos/chain/freeze.hpp>
#include <koinos/crypto/elliptic.hpp>
#include <koinos/crypto/multihash.hpp>
#include <koinos/util/base58.hpp>

#include <cassert>
#include <cstdint>
#include <string>

using namespace koinos;

int main()
{
  const auto key = crypto::private_key::regenerate(
    crypto::hash( crypto::multicodec::sha2_256, std::string( "teleno-freeze-fixture" ) ) );
  const auto address = key.get_public_key().to_address_bytes();
  const auto encoded = util::to_base58( address );
  const auto parsed = chain::parse_frozen_account( encoded + ":5:6" );
  assert( parsed && parsed->address == address );
  assert( parsed->first_height == 5 && parsed->last_height == 6 );

  for( const auto& invalid: { "", ":5:6", "invalid:5:6", "5:6", "5:6:7",
                             "-1:5:6", "5:6:3", "5:5:", "5::6" } )
    assert( !chain::parse_frozen_account( invalid ) );
  assert( !chain::parse_frozen_account( encoded + ":7:6" ) );
  assert( !chain::parse_frozen_account( encoded + ":5:6x" ) );
  assert( !chain::parse_frozen_account( encoded + ":5:18446744073709551616" ) );
  auto typo = encoded;
  typo.back() = typo.back() == '2' ? '3' : '2';
  assert( !chain::parse_frozen_account( typo + ":5:6" ) );

  chain::set_frozen_accounts( {} );
  assert( !chain::freeze_active( 5 ) );
  assert( !chain::is_frozen( address, 5 ) );
  chain::set_frozen_accounts( { *parsed } );
  assert( !chain::freeze_active( 4 ) );
  assert( chain::freeze_active( 5 ) );
  assert( chain::freeze_active( 6 ) );
  assert( !chain::freeze_active( 7 ) );
  assert( !chain::is_frozen( address, 4 ) );
  assert( chain::is_frozen( address, 5 ) );
  assert( chain::is_frozen( address, 6 ) );
  assert( !chain::is_frozen( address, 7 ) );
  assert( !chain::is_frozen( "ordinary", 5 ) );
  chain::set_frozen_accounts( {} );
  assert( !chain::freeze_active( 5 ) );
  return 0;
}
