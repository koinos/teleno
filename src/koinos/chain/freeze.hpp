#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace koinos::chain {

struct frozen_account
{
  std::string address;
  uint64_t first_height;
  uint64_t last_height;
};

std::optional< frozen_account > parse_frozen_account( const std::string& entry );

void set_frozen_accounts( std::vector< frozen_account > accounts );

bool is_frozen( const std::string& address, uint64_t height );
bool freeze_active( uint64_t height );

} // namespace koinos::chain
