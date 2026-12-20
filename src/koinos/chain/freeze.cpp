#include <koinos/chain/freeze.hpp>

#include <koinos/crypto/multihash.hpp>
#include <koinos/util/base58.hpp>

#include <algorithm>
#include <charconv>

namespace koinos::chain {

static std::vector< frozen_account > frozen_accounts;

std::optional< frozen_account > parse_frozen_account( const std::string& entry )
{
  constexpr std::size_t address_size = 25, payload_size = 21;

  const auto first = entry.find( ':' );
  const auto last  = entry.rfind( ':' );
  if( first == last )
    return {};

  std::vector< char > address;
  if( !util::decode_base58( entry.substr( 0, first ).c_str(), address, address_size )
      || address.size() != address_size )
    return {};

  const auto inner    = crypto::hash( crypto::multicodec::sha2_256, address.data(), payload_size ).digest();
  const auto checksum = crypto::hash( crypto::multicodec::sha2_256, (const char*)inner.data(), inner.size() ).digest();
  if( !std::equal( address.begin() + payload_size, address.end(), (const char*)checksum.data() ) )
    return {};

  frozen_account account{ std::string( address.begin(), address.end() ) };
  auto read_height = [ & ]( std::size_t begin, std::size_t end, uint64_t& height )
  {
    const auto result = std::from_chars( entry.data() + begin, entry.data() + end, height );
    return result.ec == std::errc() && result.ptr == entry.data() + end;
  };

  if( !read_height( first + 1, last, account.first_height )
      || !read_height( last + 1, entry.size(), account.last_height ) || account.first_height > account.last_height )
    return {};

  return account;
}

void set_frozen_accounts( std::vector< frozen_account > accounts )
{
  frozen_accounts = std::move( accounts );
}

bool is_frozen( const std::string& address, uint64_t height )
{
  return std::any_of( frozen_accounts.begin(),
                      frozen_accounts.end(),
                      [ & ]( const frozen_account& a )
                      {
                        return a.address == address && height >= a.first_height && height <= a.last_height;
                      } );
}

bool freeze_active( uint64_t height )
{
  return std::any_of( frozen_accounts.begin(),
                      frozen_accounts.end(),
                      [ & ]( const frozen_account& a )
                      {
                        return height >= a.first_height && height <= a.last_height;
                      } );
}

} // namespace koinos::chain
