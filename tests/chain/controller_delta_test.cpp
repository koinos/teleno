#include <koinos/chain/freeze.hpp>
#include "koinos/chain/controller.hpp"
#include "koinos/chain/rectify.hpp"
#include "koinos/chain/state.hpp"
#include "koinos/chain/system_calls.hpp"
#include "koinos/state_db/backends/map/map_backend.hpp"
#include "koinos/state_db/state_db.hpp"
#include "core/monolith_rpc_client.hpp"
#include "mempool/mempool_adapter.hpp"

#include <koinos/crypto/elliptic.hpp>
#include <koinos/crypto/merkle_tree.hpp>
#include <koinos/protocol/protocol.pb.h>
#include <koinos/util/base58.hpp>
#include <koinos/util/conversion.hpp>
#include <koinos/util/hex.hpp>
#include <koinos/varint.hpp>

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

using namespace koinos;

namespace {

const std::string kfs_contract_id = "1A5BmMqV5jN5zBrdkhQumAfDZBzXLPBeN9";

crypto::private_key block_signing_key()
{
  return crypto::private_key::regenerate(
    crypto::hash( crypto::multicodec::sha2_256, std::string( "teleno checked replay test seed" ) ) );
}

chain::genesis_data make_genesis(
  const std::string& genesis_address = block_signing_key().get_public_key().to_address_bytes() )
{
  chain::genesis_data genesis;
  auto* entry = genesis.add_entries();
  *entry->mutable_space() = chain::state::space::metadata();
  entry->set_key( chain::state::key::genesis_key );
  entry->set_value( genesis_address );

  chain::resource_limit_data resource_limits;
  resource_limits.set_disk_storage_cost( 10 );
  resource_limits.set_disk_storage_limit( 409'600 );
  resource_limits.set_network_bandwidth_cost( 5 );
  resource_limits.set_network_bandwidth_limit( 1'048'576 );
  resource_limits.set_compute_bandwidth_cost( 1 );
  resource_limits.set_compute_bandwidth_limit( 100'000'000 );

  entry = genesis.add_entries();
  *entry->mutable_space() = chain::state::space::metadata();
  entry->set_key( chain::state::key::resource_limit_data );
  entry->set_value( util::converter::as< std::string >( resource_limits ) );

  chain::max_account_resources max_resources;
  max_resources.set_value( 10'000'000 );
  entry = genesis.add_entries();
  *entry->mutable_space() = chain::state::space::metadata();
  entry->set_key( chain::state::key::max_account_resources );
  entry->set_value( util::converter::as< std::string >( max_resources ) );

  const std::map< std::string, uint64_t > thunk_compute = {
    { "apply_block", 16'465 },
    { "apply_call_contract_operation", 685 },
    { "apply_set_system_call_operation", 136'081 },
    { "apply_set_system_contract_operation", 8'692 },
    { "apply_transaction", 12'542 },
    { "apply_upload_contract_operation", 3'130 },
    { "call", 3'573 },
    { "check_authority", 12'653 },
    { "check_system_authority", 12'750 },
    { "consume_account_rc", 735 },
    { "consume_block_resources", 753 },
    { "deserialize_message_per_byte", 1 },
    { "deserialize_multihash_base", 102 },
    { "deserialize_multihash_per_byte", 404 },
    { "event", 1'222 },
    { "event_per_impacted", 101 },
    { "exit", 11'636 },
    { "get_account_nonce", 821 },
    { "get_account_rc", 1'072 },
    { "get_arguments", 809 },
    { "get_block", 1'134 },
    { "get_block_field", 1'417 },
    { "get_caller", 825 },
    { "get_chain_id", 1'046 },
    { "get_contract_id", 778 },
    { "get_head_info", 2'099 },
    { "get_last_irreversible_block", 772 },
    { "get_next_object", 11'181 },
    { "get_object", 1'054 },
    { "get_operation", 1'081 },
    { "get_prev_object", 15'445 },
    { "get_resource_limits", 1'227 },
    { "get_transaction", 1'584 },
    { "get_transaction_field", 1'530 },
    { "hash", 1'570 },
    { "keccak_256_base", 1'406 },
    { "keccak_256_per_byte", 1 },
    { "log", 738 },
    { "object_serialization_per_byte", 1 },
    { "post_block_callback", 741 },
    { "post_transaction_callback", 721 },
    { "pre_block_callback", 730 },
    { "pre_transaction_callback", 729 },
    { "process_block_signature", 4'499 },
    { "put_object", 1'057 },
    { "recover_public_key", 29'630 },
    { "remove_object", 893 },
    { "ripemd_160_base", 1'343 },
    { "ripemd_160_per_byte", 1 },
    { "set_account_nonce", 749 },
    { "sha1_base", 1'151 },
    { "sha1_per_byte", 1 },
    { "sha2_256_base", 1'385 },
    { "sha2_256_per_byte", 1 },
    { "sha2_512_base", 1'445 },
    { "sha2_512_per_byte", 1 },
    { "verify_account_nonce", 822 },
    { "verify_merkle_root", 1 },
    { "verify_signature", 762 },
    { "verify_vrf_proof", 144'067 },
  };

  chain::compute_bandwidth_registry registry;
  for( const auto& [ name, compute ]: thunk_compute )
  {
    auto* compute_entry = registry.add_entries();
    compute_entry->set_name( name );
    compute_entry->set_compute( compute );
  }
  entry = genesis.add_entries();
  *entry->mutable_space() = chain::state::space::metadata();
  entry->set_key( chain::state::key::compute_bandwidth_registry );
  entry->set_value( util::converter::as< std::string >( registry ) );

  entry = genesis.add_entries();
  *entry->mutable_space() = chain::state::space::metadata();
  entry->set_key( chain::state::key::block_hash_code );
  entry->set_value( util::converter::as< std::string >(
    unsigned_varint{ std::underlying_type_t< crypto::multicodec >( crypto::multicodec::sha2_256 ) } ) );
  return genesis;
}

void open_controller( chain::controller& controller )
{
  controller.open(
    std::make_shared< state_db::backends::map::map_backend >(),
    make_genesis(),
    chain::fork_resolution_algorithm::pob,
    false );
}

protocol::object_space protocol_space( const chain::object_space& space )
{
  protocol::object_space result;
  result.set_system( space.system() );
  result.set_zone( space.zone() );
  result.set_id( space.id() );
  return result;
}

chain::object_space chain_space( const protocol::object_space& space )
{
  chain::object_space result;
  result.set_system( space.system() );
  result.set_zone( space.zone() );
  result.set_id( space.id() );
  return result;
}

chain::object_space kfs_contract_space( uint32_t id )
{
  chain::object_space result;
  result.set_system( true );
  result.set_zone( util::from_base58< std::string >( kfs_contract_id ) );
  result.set_id( id );
  return result;
}

protocol::state_delta_entry make_delta_entry()
{
  protocol::state_delta_entry entry;
  *entry.mutable_object_space() = protocol_space( chain::state::space::metadata() );
  entry.set_key( "test-state-key" );
  entry.set_value( "test-state-value" );
  return entry;
}

const protocol::state_delta_entry*
find_delta_entry( const std::vector< protocol::state_delta_entry >& entries, const std::string& key )
{
  const auto itr = std::find_if( entries.begin(), entries.end(), [&]( const auto& entry ) {
    return entry.key() == key;
  } );
  return itr == entries.end() ? nullptr : &( *itr );
}

std::string serialized_database_key( const chain::object_space& space, const std::string& key )
{
  chain::database_key db_key;
  *db_key.mutable_space() = space;
  db_key.set_key( key );
  return util::converter::as< std::string >( db_key );
}

std::string merkle_root_for_entries( std::vector< std::pair< std::string, std::string > > entries )
{
  std::sort( entries.begin(), entries.end(), []( const auto& lhs, const auto& rhs ) {
    return lhs.first < rhs.first;
  } );

  std::vector< crypto::multihash > leaves;
  leaves.reserve( entries.size() * 2 );
  for( const auto& [ key, value ]: entries )
  {
    leaves.emplace_back( crypto::hash( crypto::multicodec::sha2_256, key ) );
    leaves.emplace_back( crypto::hash( crypto::multicodec::sha2_256, value ) );
  }

  return util::converter::as< std::string >( crypto::merkle_tree( crypto::multicodec::sha2_256, leaves ).root()->hash() );
}

std::string genesis_merkle_root()
{
  const auto genesis = make_genesis();
  state_db::database db;
  auto lock = db.get_unique_lock();
  db.open(
    std::make_shared< state_db::backends::map::map_backend >(),
    [ genesis ]( state_db::state_node_ptr root ) {
      for( const auto& entry: genesis.entries() )
        root->put_object( entry.space(), entry.key(), &entry.value() );

      auto chain_id = util::converter::as< std::string >( crypto::hash( crypto::multicodec::sha2_256, genesis ) );
      root->put_object( chain::state::space::metadata(), chain::state::key::chain_id, &chain_id );
    },
    state_db::pob_comparator,
    lock );
  return util::converter::as< std::string >( db.get_root( lock )->merkle_root() );
}

std::string state_delta_merkle_root( const std::vector< protocol::state_delta_entry >& entries )
{
  std::vector< std::pair< std::string, std::string > > merkle_entries;
  merkle_entries.reserve( entries.size() );
  for( const auto& entry: entries )
  {
    merkle_entries.emplace_back(
      serialized_database_key( chain_space( entry.object_space() ), entry.key() ),
      entry.has_value() ? entry.value() : std::string() );
  }
  return merkle_root_for_entries( merkle_entries );
}

std::string state_delta_merkle_root( const protocol::state_delta_entry& entry )
{
  return state_delta_merkle_root( std::vector< protocol::state_delta_entry >{ entry } );
}

protocol::block make_block()
{
  protocol::block block;
  block.mutable_header()->set_height( 1 );
  block.mutable_header()->set_previous(
    util::converter::as< std::string >( crypto::multihash::zero( crypto::multicodec::sha2_256 ) ) );
  block.mutable_header()->set_previous_state_merkle_root( genesis_merkle_root() );
  block.mutable_header()->set_timestamp( std::chrono::duration_cast< std::chrono::milliseconds >(
                                           std::chrono::system_clock::now().time_since_epoch() )
                                           .count() );
  block.set_id( util::converter::as< std::string >(
    crypto::hash( crypto::multicodec::sha2_256, block.header() ) ) );
  return block;
}

protocol::block make_signed_block( uint64_t height,
                                   const std::string& previous,
                                   const std::string& previous_root,
                                   uint64_t timestamp )
{
  protocol::block block;
  block.mutable_header()->set_height( height );
  block.mutable_header()->set_previous( previous );
  block.mutable_header()->set_previous_state_merkle_root( previous_root );
  block.mutable_header()->set_timestamp( timestamp );

  const std::vector< crypto::multihash > transaction_hashes;
  block.mutable_header()->set_transaction_merkle_root( util::converter::as< std::string >(
    crypto::merkle_tree( crypto::multicodec::sha2_256, transaction_hashes ).root()->hash() ) );
  block.set_id( util::converter::as< std::string >(
    crypto::hash( crypto::multicodec::sha2_256, block.header() ) ) );

  auto signer = block_signing_key();
  block.set_signature( util::converter::as< std::string >(
    signer.sign_compact( util::converter::to< crypto::multihash >( block.id() ) ) ) );
  return block;
}

protocol::block_receipt make_receipt( const protocol::block& block,
                                      const std::vector< protocol::state_delta_entry >& entries )
{
  protocol::block_receipt receipt;
  receipt.set_id( block.id() );
  receipt.set_height( block.header().height() );
  for( const auto& entry: entries )
    *receipt.add_state_delta_entries() = entry;
  receipt.set_state_merkle_root( state_delta_merkle_root( entries ) );
  return receipt;
}

protocol::block_receipt make_receipt( const protocol::block& block, const protocol::state_delta_entry& entry )
{
  return make_receipt( block, std::vector< protocol::state_delta_entry >{ entry } );
}

std::string pending_root_string( const state_db::abstract_state_node_ptr& node )
{
  return util::converter::as< std::string >( node->pending_merkle_root() );
}

void apply_delta_entries( const state_db::abstract_state_node_ptr& node,
                          const std::vector< protocol::state_delta_entry >& entries,
                          bool preserve_remove_tombstones )
{
  for( const auto& entry: entries )
  {
    const auto space = chain_space( entry.object_space() );
    if( entry.has_value() )
    {
      const auto& value = entry.value();
      node->put_object( space, entry.key(), &value );
    }
    else if( preserve_remove_tombstones )
    {
      node->remove_object_preserve_tombstone( space, entry.key() );
    }
    else
    {
      node->remove_object( space, entry.key() );
    }
  }
}

state_db::state_node_ptr make_parent_state_with_existing_contract_key( state_db::database& db )
{
  auto lock = db.get_unique_lock();
  db.open(
    std::make_shared< state_db::backends::map::map_backend >(),
    []( state_db::state_node_ptr root ) {
      const auto genesis = make_genesis();
      for( const auto& entry: genesis.entries() )
        root->put_object( entry.space(), entry.key(), &entry.value() );

      auto chain_id = util::converter::as< std::string >( crypto::hash( crypto::multicodec::sha2_256, genesis ) );
      root->put_object( chain::state::space::metadata(), chain::state::key::chain_id, &chain_id );

      const std::string value = "parent-contract-value";
      root->put_object( chain::state::space::metadata(), "contract-key-A", &value );
    },
    state_db::pob_comparator,
    lock );
  return db.get_root( lock );
}

state_db::state_node_ptr make_parent_state_with_existing_kfs_project_order( state_db::database& db )
{
  auto lock = db.get_unique_lock();
  db.open(
    std::make_shared< state_db::backends::map::map_backend >(),
    []( state_db::state_node_ptr root ) {
      const auto genesis = make_genesis();
      for( const auto& entry: genesis.entries() )
        root->put_object( entry.space(), entry.key(), &entry.value() );

      auto chain_id = util::converter::as< std::string >( crypto::hash( crypto::multicodec::sha2_256, genesis ) );
      root->put_object( chain::state::space::metadata(), chain::state::key::chain_id, &chain_id );

      const std::string current_order_entry = "fund.project id=7 status=active total_votes=100";
      root->put_object( kfs_contract_space( 2 ), "active/by_votes/0000000100/project/0000000007", &current_order_entry );
    },
    state_db::pob_comparator,
    lock );
  return db.get_root( lock );
}

void assert_throws_with( const std::function< void() >& fn, const std::string& expected )
{
  bool threw = false;
  try
  {
    fn();
  }
  catch( const std::exception& e )
  {
    threw = true;
    assert( std::string( e.what() ).find( expected ) != std::string::npos );
  }
  assert( threw );
}

void test_freeze_replay()
{
  const auto frozen = crypto::private_key::regenerate(
    crypto::hash( crypto::multicodec::sha2_256, std::string( "teleno-freeze-replay-fixture" ) ) )
                        .get_public_key().to_address_bytes();
  chain::set_frozen_accounts( { { frozen, 1, 1 } } );
  assert( chain::freeze_active( 1 ) );
  chain::controller c;
  c.open( std::make_shared< state_db::backends::map::map_backend >(),
          make_genesis( "synthetic-genesis" ),
          chain::fork_resolution_algorithm::pob,
          false );

  const auto initial = c.get_head_info();
  protocol::block block;
  auto* header = block.mutable_header();
  header->set_height( 1 );
  header->set_timestamp( 1 );
  header->set_previous( initial.head_topology().id() );
  header->set_previous_state_merkle_root( initial.head_state_merkle_root() );
  header->set_signer( frozen );
  header->set_transaction_merkle_root( "unused" );
  block.set_id( util::converter::as< std::string >( crypto::hash( crypto::multicodec::sha2_256, *header ) ) );
  block.set_signature( "unused" );
  const auto receipt = make_receipt( block, make_delta_entry() );

  const auto reject = [&]( const std::function< void() >& fn )
  {
    assert_throws_with( fn, "a frozen address is the signer of the block" );
    assert( c.get_head_info().head_topology().id() == initial.head_topology().id() );
    assert( c.get_head_info().head_state_merkle_root() == initial.head_state_merkle_root() );
  };
  reject( [&] { c.apply_block_delta_checked( block, receipt, receipt.state_merkle_root(), 2 ); } );
  reject( [&] { c.apply_block_delta( block, receipt, 1 ); } );
  rpc::chain::submit_block_request request;
  *request.mutable_block() = block;
  reject( [&] { c.submit_block( request ); } );

  for( const bool as_payer: { true, false } )
  {
    rpc::chain::submit_transaction_request local;
    local.set_broadcast( false );
    auto* tx = local.mutable_transaction();
    auto* fields = tx->mutable_header();
    fields->set_chain_id( c.get_chain_id().chain_id() );
    fields->set_payer( as_payer ? frozen : "ordinary" );
    if( !as_payer )
      fields->set_payee( frozen );
    fields->set_rc_limit( 1'000'000 );
    fields->set_operation_merkle_root( "unused" );
    tx->set_id( util::converter::as< std::string >( crypto::hash( crypto::multicodec::sha2_256, *fields ) ) );
    tx->add_signatures( "unused" );
    assert_throws_with( [&] { c.submit_transaction( local ); }, "a frozen address is payer or payee" );
    assert( c.get_head_info().head_topology().id() == initial.head_topology().id() );
    assert( c.get_head_info().head_state_merkle_root() == initial.head_state_merkle_root() );
  }
  chain::set_frozen_accounts( {} );
}

void test_apply_block_delta_rejects_parent_state_merkle_mismatch()
{
  chain::controller controller;
  open_controller( controller );
  const auto entry = make_delta_entry();
  auto block = make_block();
  block.mutable_header()->set_previous_state_merkle_root( "wrong-parent-state-root" );
  const auto receipt = make_receipt( block, entry );

  assert_throws_with(
    [&]() {
      controller.apply_block_delta( block, receipt, 1 );
    },
    "block previous state merkle mismatch" );
}

void test_apply_block_delta_rejects_receipt_state_merkle_mismatch()
{
  chain::controller controller;
  open_controller( controller );
  const auto entry = make_delta_entry();
  const auto block = make_block();
  auto receipt = make_receipt( block, entry );
  receipt.set_state_merkle_root( "wrong-receipt-state-root" );

  assert_throws_with(
    [&]() {
      controller.apply_block_delta( block, receipt, 1 );
    },
    "block receipt state merkle mismatch" );
}

void test_apply_block_delta_preserves_absent_remove_tombstone()
{
  chain::controller controller;
  open_controller( controller );

  protocol::state_delta_entry entry;
  *entry.mutable_object_space() = protocol_space( chain::state::space::metadata() );
  entry.set_key( "absent-state-key" );

  const auto block   = make_block();
  const auto receipt = make_receipt( block, entry );

  controller.apply_block_delta( block, receipt, 1 );
  assert( controller.get_head_info().head_topology().id() == block.id() );
  assert( controller.get_head_info().head_state_merkle_root() == receipt.state_merkle_root() );
}

void test_exact_historical_root_exception()
{
  const auto block_id = util::from_hex< std::string >(
    "0x1220a97d7b0567ad55e3b04446a2bef447335cfd676668b069544b04a4719146d586" );
  const auto honest_root = util::from_hex< std::string >(
    "0x12203a22d59290a838dd49c87f57fe80319636950948f6b9aaf02287c03bb36e5f68" );
  const auto signed_root = util::from_hex< std::string >(
    "0x12209948b54dee01acd8528cf15dec02366b76e7739aedaf4487859bf6d0d182d690" );

  assert( chain::acceptable_rectified_previous_root( block_id, honest_root, signed_root ) );

  auto changed_block = block_id;
  changed_block.back() ^= 0x01;
  assert( !chain::acceptable_rectified_previous_root( changed_block, honest_root, signed_root ) );

  auto changed_honest_root = honest_root;
  changed_honest_root.back() ^= 0x01;
  assert( !chain::acceptable_rectified_previous_root( block_id, changed_honest_root, signed_root ) );

  auto changed_signed_root = signed_root;
  changed_signed_root.back() ^= 0x01;
  assert( !chain::acceptable_rectified_previous_root( block_id, honest_root, changed_signed_root ) );
}

protocol::block_receipt tampered_receipt( protocol::block_receipt receipt )
{
  receipt.clear_state_merkle_root();
  auto* extra_remove = receipt.add_state_delta_entries();
  extra_remove->mutable_object_space()->set_system( true );
  extra_remove->set_key( "checked-replay-extra-remove" );
  return receipt;
}

void test_checked_replay_clean_fallback_and_halt()
{
  chain::controller source;
  open_controller( source );

  const auto now = std::chrono::duration_cast< std::chrono::milliseconds >(
                     std::chrono::system_clock::now().time_since_epoch() )
                     .count();
  const auto zero_id = util::converter::as< std::string >(
    crypto::multihash::zero( crypto::multicodec::sha2_256 ) );

  const auto block_1 = make_signed_block(
    1,
    zero_id,
    source.get_head_info().head_state_merkle_root(),
    now );
  rpc::chain::submit_block_request request_1;
  *request_1.mutable_block() = block_1;
  const auto receipt_1       = source.submit_block( request_1, 2 ).receipt();
  assert( !receipt_1.state_merkle_root().empty() );

  const auto block_2 = make_signed_block(
    2,
    block_1.id(),
    source.get_head_info().head_state_merkle_root(),
    now + 1'000 );
  rpc::chain::submit_block_request request_2;
  *request_2.mutable_block() = block_2;
  const auto receipt_2       = source.submit_block( request_2, 2 ).receipt();
  assert( !receipt_2.state_merkle_root().empty() );

  chain::controller replay;
  open_controller( replay );
  assert( !replay.apply_block_delta_checked( block_1, receipt_1, receipt_1.state_merkle_root(), 2 ) );
  assert( replay.get_head_info().head_topology().id() == block_1.id() );
  assert( replay.get_head_info().head_state_merkle_root() == receipt_1.state_merkle_root() );

  assert( replay.apply_block_delta_checked(
    block_2,
    tampered_receipt( receipt_2 ),
    receipt_2.state_merkle_root(),
    2 ) );
  assert( replay.get_head_info().head_topology().id() == block_2.id() );
  assert( replay.get_head_info().head_state_merkle_root() == receipt_2.state_merkle_root() );

  chain::controller halt;
  open_controller( halt );
  const auto unreachable_root = util::converter::as< std::string >(
    crypto::hash( crypto::multicodec::sha2_256, std::string( "unreachable checked replay root" ) ) );
  assert_throws_with(
    [&]() {
      halt.apply_block_delta_checked( block_1, tampered_receipt( receipt_1 ), unreachable_root, 2 );
    },
    "re-executed block does not reproduce the consensus state merkle root" );
  assert( halt.get_head_info().head_topology().height() == 0 );
  assert( halt.get_head_info().head_topology().id() == zero_id );
  assert( halt.get_head_info().head_state_merkle_root() == genesis_merkle_root() );

  // The rejected writable node must be gone and the last validated parent
  // must remain usable for a later correct attempt.
  assert( !halt.apply_block_delta_checked(
    block_1,
    receipt_1,
    receipt_1.state_merkle_root(),
    2 ) );
  assert( halt.get_head_info().head_topology().id() == block_1.id() );
  assert( halt.get_head_info().head_state_merkle_root() == receipt_1.state_merkle_root() );
}

void test_transient_contract_state_delta_requires_preserved_tombstone()
{
  state_db::database db;
  auto parent = make_parent_state_with_existing_contract_key( db );

  auto expected_node = parent->create_anonymous_node();
  const auto space   = chain::state::space::metadata();

  const std::string value_b = "intermediate-contract-value";
  const std::string value_c = "final-contract-value";

  expected_node->remove_object( space, "contract-key-A" );
  expected_node->put_object( space, "contract-key-B", &value_b );
  expected_node->remove_object( space, "contract-key-B" );
  expected_node->put_object( space, "contract-key-C", &value_c );

  const auto receipt_entries = expected_node->get_delta_entries();
  const auto expected_root   = pending_root_string( expected_node );

  assert( receipt_entries.size() == 3 );

  const auto* entry_a = find_delta_entry( receipt_entries, "contract-key-A" );
  const auto* entry_b = find_delta_entry( receipt_entries, "contract-key-B" );
  const auto* entry_c = find_delta_entry( receipt_entries, "contract-key-C" );

  assert( entry_a );
  assert( entry_b );
  assert( entry_c );
  assert( !entry_a->has_value() );
  assert( !entry_b->has_value() );
  assert( entry_c->has_value() );
  assert( entry_c->value() == value_c );

  auto normal_replay_node = parent->create_anonymous_node();
  apply_delta_entries( normal_replay_node, receipt_entries, false );
  assert( pending_root_string( normal_replay_node ) != expected_root );

  auto preserved_tombstone_replay_node = parent->create_anonymous_node();
  apply_delta_entries( preserved_tombstone_replay_node, receipt_entries, true );
  assert( pending_root_string( preserved_tombstone_replay_node ) == expected_root );
}

void test_kfs_project_order_delta_requires_preserved_tombstone()
{
  state_db::database db;
  auto parent = make_parent_state_with_existing_kfs_project_order( db );

  auto expected_node = parent->create_anonymous_node();
  const auto space   = kfs_contract_space( 2 );

  const std::string intermediate_order_entry = "fund.project id=7 status=active total_votes=175";
  const std::string final_order_entry        = "fund.project id=7 status=active total_votes=250";

  expected_node->remove_object( space, "active/by_votes/0000000100/project/0000000007" );
  expected_node->put_object( space, "active/by_votes/0000000175/project/0000000007", &intermediate_order_entry );
  expected_node->remove_object( space, "active/by_votes/0000000175/project/0000000007" );
  expected_node->put_object( space, "active/by_votes/0000000250/project/0000000007", &final_order_entry );

  const auto receipt_entries = expected_node->get_delta_entries();
  const auto expected_root   = pending_root_string( expected_node );

  assert( receipt_entries.size() == 3 );

  const auto* old_order =
    find_delta_entry( receipt_entries, "active/by_votes/0000000100/project/0000000007" );
  const auto* transient_order =
    find_delta_entry( receipt_entries, "active/by_votes/0000000175/project/0000000007" );
  const auto* final_order =
    find_delta_entry( receipt_entries, "active/by_votes/0000000250/project/0000000007" );

  assert( old_order );
  assert( transient_order );
  assert( final_order );
  assert( !old_order->has_value() );
  assert( !transient_order->has_value() );
  assert( final_order->has_value() );
  assert( final_order->value() == final_order_entry );
  const auto final_order_space = chain_space( final_order->object_space() );
  assert( final_order_space.system() == space.system() );
  assert( final_order_space.zone() == space.zone() );
  assert( final_order_space.id() == space.id() );

  auto normal_replay_node = parent->create_anonymous_node();
  apply_delta_entries( normal_replay_node, receipt_entries, false );
  assert( pending_root_string( normal_replay_node ) != expected_root );

  auto preserved_tombstone_replay_node = parent->create_anonymous_node();
  apply_delta_entries( preserved_tombstone_replay_node, receipt_entries, true );
  assert( pending_root_string( preserved_tombstone_replay_node ) == expected_root );
}

protocol::transaction make_signed_noop_transaction( chain::controller& controller, uint64_t nonce_value = 1 )
{
  protocol::transaction tx;
  auto* header = tx.mutable_header();
  header->set_payer( block_signing_key().get_public_key().to_address_bytes() );
  header->set_chain_id( controller.get_chain_id().chain_id() );
  header->set_rc_limit( 1'000'000 );
  chain::value_type nonce; nonce.set_uint64_value( nonce_value );
  header->set_nonce( util::converter::as< std::string >( nonce ) );
  const std::vector< crypto::multihash > operations;
  header->set_operation_merkle_root( util::converter::as< std::string >(
    crypto::merkle_tree( crypto::multicodec::sha2_256, operations ).root()->hash() ) );
  tx.set_id( util::converter::as< std::string >( crypto::hash( crypto::multicodec::sha2_256, *header ) ) );
  tx.add_signatures( util::converter::as< std::string >(
    block_signing_key().sign_compact( util::converter::to< crypto::multihash >( tx.id() ) ) ) );
  return tx;
}

void test_transaction_work_lifetime_and_receipt_parity()
{
  using namespace node;
  auto early = std::make_shared< MonolithRpcClient >( nullptr, nullptr, nullptr,
    MonolithRpcClient::TransactionAdmission{}, TransactionWorkLimits{ 1, 0 } );
  chain::controller unopened;
  unopened.set_client( early );
  protocol::transaction empty;
  auto occupied = early->reserve_transaction_work( empty );
  bool local = false;
  try { unopened.submit_transaction( {} ); }
  catch( const LocalCapacityExceeded& ) { local = true; }
  assert( local && early->transaction_work_snapshot().jobs == 1 );
  occupied.reset();
  bool invalid = false;
  try { unopened.submit_transaction( {} ); }
  catch( const LocalCapacityExceeded& ) { assert( false ); }
  catch( const std::exception& ) { invalid = true; }
  assert( invalid && early->transaction_work_snapshot().jobs == 0 );

  chain::controller controller, legacy;
  open_controller( controller ); open_controller( legacy );
  rpc::chain::submit_transaction_request request;
  *request.mutable_transaction() = make_signed_noop_transaction( controller );
  request.set_broadcast( false );
  const auto expected = legacy.submit_transaction( request );
  const auto root = controller.get_head_info().head_state_merkle_root();
  mempool::mempool pool( state_db::fork_resolution_algorithm::fifo, { 1, 0 }, 64 * 1024 * 1024 );
  MempoolAdapter adapter( pool );
  EventBus bus;
  unsigned admission_calls = 0, notifications = 0;
  bool refuse_admission = true;
  std::shared_ptr< MonolithRpcClient > client;
  client = std::make_shared< MonolithRpcClient >( nullptr, &adapter, &bus,
    [&]( const broadcast::transaction_accepted& accepted ) {
      const auto usage = client->transaction_work_snapshot();
      assert( usage.jobs == 1 && usage.wire_bytes == request.transaction().ByteSizeLong() );
      ++admission_calls;
      if( refuse_admission ) throw std::runtime_error( "synthetic insertion refusal" );
      adapter.add_transaction_accepted( accepted );
    }, TransactionWorkLimits{ 1, request.transaction().ByteSizeLong() }, pool.memory_budget() );
  bus.on_transaction_accepted.connect( [&]( const broadcast::transaction_accepted& ) {
    assert( client->transaction_work_snapshot().jobs == 1 && pool.pending_transaction_count() == 1 );
    ++notifications;
    bool refused = false;
    try { controller.submit_transaction( {} ); } catch( const LocalCapacityExceeded& ) { refused = true; }
    assert( refused );
    throw std::runtime_error( "synthetic post-insertion observer failure" );
  } );
  controller.set_client( client );
  assert( controller.submit_transaction( request ).SerializeAsString() == expected.SerializeAsString() );
  assert( !client->transaction_work_snapshot().jobs && !admission_calls );
  assert( controller.get_head_info().head_state_merkle_root() == root );
  const auto memory_before_receipts = pool.get_aggregate_memory_usage().accounted_bytes;
  {
    std::vector< rpc::chain::submit_transaction_response > held_receipts;
    for( unsigned n = 0; n < 32; ++n )
      held_receipts.push_back( controller.submit_transaction( request ) );
    assert( pool.get_aggregate_memory_usage().accounted_bytes > memory_before_receipts + 1024 );
    assert( !client->transaction_work_snapshot().jobs );
    for( const auto& response: held_receipts ) assert( response.SerializeAsString() == expected.SerializeAsString() );
  }
  assert( pool.get_aggregate_memory_usage().accounted_bytes == memory_before_receipts );


  request.set_broadcast( true );
  struct Preparation
  {
    mempool::mempool* pool;
    const rpc::chain::submit_transaction_response* expected;
    unsigned* admission_calls;
    unsigned prior_admissions = 0, calls = 0;
    enum { capacity, allocation, succeed } mode = capacity;
    std::string encoded;
    OwnedMemoryBudget::Lease transport_workspace;
  } preparation{ &pool, &expected, &admission_calls };
  const TransactionResponsePreparer prepare{
    &preparation, []( void* context, const rpc::chain::submit_transaction_response& response ) {
      auto& p = *static_cast< Preparation* >( context );
      ++p.calls;
      assert( *p.admission_calls == p.prior_admissions && !p.pool->pending_transaction_count() );
      assert( response.SerializeAsString() == p.expected->SerializeAsString() );
      if( p.mode == Preparation::capacity ) throw LocalCapacityExceeded( LocalCapacityReason::mempool_memory );
      if( p.mode == Preparation::allocation ) throw std::bad_alloc();
      p.encoded = response.SerializeAsString();
      p.transport_workspace = p.pool->memory_budget().reserve( 4096 );
    }
  };
  // Both response preparation failures precede actual native mempool insertion.
  // The signed transaction is retryable and the anonymous execution root stays
  // unchanged. The following existing admission/notification checks still run.
  local = false;
  try { controller.submit_transaction( request, prepare ); }
  catch( const LocalCapacityExceeded& ) { local = true; }
  assert( local && preparation.calls == 1 && !admission_calls && !notifications );
  assert( !pool.pending_transaction_count() && !client->transaction_work_snapshot().jobs );
  preparation.mode = Preparation::allocation;
  bool preparation_allocation_failed = false;
  try { controller.submit_transaction( request, prepare ); }
  catch( const std::bad_alloc& ) { preparation_allocation_failed = true; }
  assert( preparation_allocation_failed && preparation.calls == 2 && !admission_calls && !notifications );
  assert( !pool.pending_transaction_count() && controller.get_head_info().head_state_merkle_root() == root );
  preparation.mode = Preparation::succeed;
  bool failed = false;
  try { controller.submit_transaction( request, prepare ); } catch( const std::exception& ) { failed = true; }
  assert( failed && admission_calls == 1 && !notifications && !pool.pending_transaction_count() );
  assert( !client->transaction_work_snapshot().jobs && !client->transaction_work_snapshot().wire_bytes );
  refuse_admission = false;
  preparation.prior_admissions = admission_calls;
  const auto accepted = controller.submit_transaction( request, prepare );
  assert( accepted.SerializeAsString() == expected.SerializeAsString() );
  assert( admission_calls == 2 && notifications == 1 && pool.pending_transaction_count() == 1 );
  assert( pool.get_pending_record_usage().owners == 1 );
  assert( client->transaction_notification_failures() == 1 && !client->transaction_work_snapshot().jobs );
  assert( preparation.calls == 4 && preparation.encoded == expected.SerializeAsString() );
  const auto retained_output = pool.get_aggregate_memory_usage().accounted_bytes;
  preparation.transport_workspace.reset();
  std::string().swap( preparation.encoded );
  assert( pool.get_aggregate_memory_usage().accounted_bytes <= retained_output - 4096 );
  assert( pool.pending_transaction_count() == 1 );
  // Duplicate/nonce refusal releases credit without a second insertion/event.
  failed = false;
  try { controller.submit_transaction( request ); } catch( const std::exception& ) { failed = true; }
  assert( failed && admission_calls == 2 && notifications == 1 && !client->transaction_work_snapshot().jobs );
  assert( controller.get_head_info().head_state_merkle_root() == root );

  // Notification-only (disabled-mempool wiring) still uses the work budget.
  mempool::mempool unused_pool;
  MempoolAdapter unused_adapter( unused_pool );
  EventBus notifications_only;
  unsigned only_events = 0;
  notifications_only.on_transaction_accepted.connect( [&]( const auto& ) { ++only_events; } );
  auto disabled_mempool = std::make_shared< MonolithRpcClient >( nullptr, &unused_adapter, &notifications_only,
    MonolithRpcClient::TransactionAdmission{}, TransactionWorkLimits{ 1, 0 } );
  legacy.set_client( disabled_mempool );
  assert( legacy.submit_transaction( request ).SerializeAsString() == expected.SerializeAsString() );
  assert( only_events == 1 && !unused_pool.pending_transaction_count() && !disabled_mempool->transaction_work_snapshot().jobs );

  // The actual signed native path reports retained-record capacity before any
  // accepted notification. Removing the last owner permits explicit retry.
  auto next = request;
  *next.mutable_transaction() = make_signed_noop_transaction( controller, 2 );
  assert( next.transaction().ByteSizeLong() == request.transaction().ByteSizeLong() );
  local = false;
  try { controller.submit_transaction( next ); }
  catch( const LocalCapacityExceeded& e ) {
    local = true; assert( std::string( e.reason_code() ) == "pending_record_capacity" );
  }
  assert( local && admission_calls == 3 && notifications == 1 && pool.pending_transaction_count() == 1 );
  assert( pool.get_pending_record_usage().owners == 1 && pool.get_pending_record_usage().refusals == 1 );
  assert( !client->transaction_work_snapshot().jobs && !client->transaction_work_snapshot().wire_bytes );
  assert( controller.get_head_info().head_state_merkle_root() == root );
  pool.remove_pending_transactions( { request.transaction().id() } );
  assert( !pool.get_pending_record_usage().owners );
  controller.submit_transaction( request );
  assert( admission_calls == 4 && notifications == 2 && pool.get_pending_record_usage().owners == 1 );

  // Saturating transaction work must not gate canonical replay/full fallback.
  auto hold = client->reserve_transaction_work( request.transaction() );
  const auto memory_before_block = pool.get_aggregate_memory_usage();
  auto all_memory = pool.memory_budget().reserve( memory_before_block.limit_bytes - memory_before_block.accounted_bytes );
  chain::controller reference; open_controller( reference );
  const auto now = std::chrono::duration_cast< std::chrono::milliseconds >(
    std::chrono::system_clock::now().time_since_epoch() ).count();
  auto block = make_signed_block( 1, reference.get_head_info().head_topology().id(), root, now );
  rpc::chain::submit_block_request block_request; *block_request.mutable_block() = block;
  const auto correct = reference.submit_block( block_request, 2 ).receipt();
  auto wrong = make_receipt( block, make_delta_entry() );
  {
    OwnedMemoryBudget::Scope synchronous_callback( pool.memory_budget(), false );
    assert( controller.apply_block_delta_checked( block, wrong, correct.state_merkle_root(), 2 ) );
  }
  assert( controller.get_head_info().head_state_merkle_root() == correct.state_merkle_root() );
  assert( controller.get_head_info().head_topology().height() == 1 && client->transaction_work_snapshot().jobs == 1 );
  assert( pool.get_pending_record_usage().owners == 1 );
  all_memory.reset();
  hold.reset(); assert( !client->transaction_work_snapshot().jobs );
  assert( pool.get_aggregate_memory_usage().peak_accounted_bytes > 0 );
}

// A controlled backend failure exercises transaction dispatch/classification,
// not actual Fizzy allocation or whole-controller machine-wide OOM recovery.
class AllocationFailureBackend : public vm_manager::vm_backend
{
public:
  bool fail = true, capacity = false;
  unsigned calls = 0;
  std::string backend_name() override { return "allocation-test"; }
  void initialize() override {}
  void run( vm_manager::abstract_host_api&, const std::string&, const std::string& ) override
  {
    ++calls;
    if( fail )
    {
      if( capacity ) throw node::LocalCapacityExceeded( node::LocalCapacityReason::mempool_memory );
      throw std::bad_alloc();
    }
  }
};

void test_vm_allocation_failure_is_not_a_transaction_reversion()
{
  chain::controller signing_context; open_controller( signing_context );
  const auto original = make_genesis();
  const auto chain_id = signing_context.get_chain_id().chain_id();
  const auto account = block_signing_key().get_public_key().to_address_bytes();
  for( bool authorization : { false, true } )
  {
    state_db::database db;
    auto lock = db.get_unique_lock();
    db.open( std::make_shared< state_db::backends::map::map_backend >(),
      [&]( state_db::state_node_ptr root ) {
        for( const auto& entry : original.entries() ) root->put_object( entry.space(), entry.key(), &entry.value() );
        root->put_object( chain::state::space::metadata(), chain::state::key::chain_id, &chain_id );
        const std::string code = "controlled backend fixture";
        root->put_object( chain::state::space::contract_bytecode(), account, &code );
        chain::contract_metadata_object meta;
        meta.set_hash( "controlled-module-id" );
        meta.set_authorizes_transaction_application( authorization );
        const auto encoded = util::converter::as< std::string >( meta );
        root->put_object( chain::state::space::contract_metadata(), account, &encoded );
      }, state_db::pob_comparator, lock );
    const auto root = db.get_root( lock );
    const auto before = pending_root_string( root );
    auto tx = make_signed_noop_transaction( signing_context );
    tx.add_operations()->mutable_call_contract()->set_contract_id( account );
    const std::vector< crypto::multihash > ops = { crypto::hash( crypto::multicodec::sha2_256, tx.operations( 0 ) ) };
    tx.mutable_header()->set_operation_merkle_root( util::converter::as< std::string >(
      crypto::merkle_tree( crypto::multicodec::sha2_256, ops ).root()->hash() ) );
    tx.set_id( util::converter::as< std::string >( crypto::hash( crypto::multicodec::sha2_256, tx.header() ) ) );
    tx.clear_signatures();
    tx.add_signatures( util::converter::as< std::string >(
      block_signing_key().sign_compact( util::converter::to< crypto::multihash >( tx.id() ) ) ) );
    for( bool quota : { false, true } )
    for( const auto intent : { chain::intent::transaction_application,
                              chain::intent::block_application, chain::intent::block_proposal } )
    {
      auto backend = std::make_shared< AllocationFailureBackend >();
      backend->capacity = quota;
      chain::execution_context ctx( backend, intent );
      ctx.set_state_node( root->create_anonymous_node(), root );
      ctx.push_frame( { .call_privilege = chain::privilege::kernel_mode } );
      if( intent == chain::intent::transaction_application ) ctx.receipt() = protocol::transaction_receipt{};
      else ctx.receipt() = protocol::block_receipt{};
      ctx.resource_meter().set_resource_limit_data( chain::system_call::get_resource_limits( ctx ) );
      bool local = false;
      try { chain::system_call::apply_transaction( ctx, tx ); }
      catch( const node::LocalCapacityExceeded& e )
      { local = quota && std::strcmp( e.reason_code(), "mempool_memory_capacity" ) == 0; }
      catch( const std::bad_alloc& ) { local = !quota; }
      assert( local && backend->calls == 1 && pending_root_string( root ) == before );
      if( intent == chain::intent::transaction_application )
        assert( std::get< protocol::transaction_receipt >( ctx.receipt() ).id().empty() );
      else assert( std::get< protocol::block_receipt >( ctx.receipt() ).transaction_receipts_size() == 0 );
      ctx.clear_state_node(); // The failed attempt is discarded, never committed.
    }
  }
}

} // namespace

int main( int argc, char** argv )
{
  if( argc == 2 && std::string( argv[ 1 ] ) == "--freeze-replay" )
  {
    test_freeze_replay();
    return 0;
  }
  test_apply_block_delta_rejects_parent_state_merkle_mismatch();
  test_apply_block_delta_rejects_receipt_state_merkle_mismatch();
  test_apply_block_delta_preserves_absent_remove_tombstone();
  test_exact_historical_root_exception();
  test_checked_replay_clean_fallback_and_halt();
  test_transient_contract_state_delta_requires_preserved_tombstone();
  test_kfs_project_order_delta_requires_preserved_tombstone();
  test_transaction_work_lifetime_and_receipt_parity();
  test_vm_allocation_failure_is_not_a_transaction_reversion();
  return 0;
}
