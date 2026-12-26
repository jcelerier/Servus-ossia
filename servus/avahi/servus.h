/* Copyright (c) 2014-2016, Stefan.Eilemann@epfl.ch
 *                          Juan Hernando <jhernando@fi.upm.es>
 *
 * This file is part of Servus <https://github.com/HBPVIS/Servus>
 *
 * This library is free software; you can redistribute it and/or modify it under
 * the terms of the GNU Lesser General Public License version 3.0 as published
 * by the Free Software Foundation.
 *
 * This library is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
 * FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public License for more
 * details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this library; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */

#include <avahi-client/client.h>
#include <avahi-client/lookup.h>
#include <avahi-client/publish.h>
#include <avahi-common/error.h>
#include <avahi-common/simple-watch.h>

#include <net/if.h>
#include <arpa/inet.h>
#include <poll.h>
#include <stdexcept>

#include <atomic>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <sstream>
#include <thread>

#include <dlfcn.h>
using ScopedLock = std::unique_lock< std::mutex >;
namespace chrono = std::chrono;

#define WARN std::cerr << __FILE__ << ":" << __LINE__ << ": "

namespace servus
{
namespace avahi
{

inline int64_t _elapsedMilliseconds(
    const chrono::steady_clock::time_point& startTime )
{
  return chrono::duration_cast< chrono::milliseconds >(
      chrono::steady_clock::now() - startTime ).count();
}

class dylib_loader
{
public:
  explicit dylib_loader(const char* const so)
  {
    impl = dlopen(so, RTLD_LAZY | RTLD_LOCAL | RTLD_NODELETE);
    if(!impl)
    {
      std::stringstream err;
      err << so << ": not found. Functionality may be reduced.";
      throw std::runtime_error(err.str());
    }
  }

  dylib_loader(const dylib_loader&) noexcept = delete;
  dylib_loader& operator=(const dylib_loader&) noexcept = delete;
  dylib_loader(dylib_loader&& other)
  {
    impl = other.impl;
    other.impl = nullptr;
  }

  dylib_loader& operator=(dylib_loader&& other) noexcept
  {
    impl = other.impl;
    other.impl = nullptr;
    return *this;
  }

  ~dylib_loader()
  {
    if (impl)
    {
      dlclose(impl);
    }
  }

  template <typename T>
  T symbol(const char* const sym) const noexcept
  {
    return (T)dlsym(impl, sym);
  }

  operator bool() const { return bool(impl); }

private:
  void* impl{};
};

class libavahi
{
public:
  decltype(&::avahi_strerror) strerror{};

  decltype(&::avahi_simple_poll_new) simple_poll_new{};
  decltype(&::avahi_simple_poll_get) simple_poll_get{};
  decltype(&::avahi_simple_poll_wakeup) simple_poll_wakeup{};
  decltype(&::avahi_simple_poll_set_func) simple_poll_set_func{};
  decltype(&::avahi_simple_poll_free) simple_poll_free{};
  decltype(&::avahi_simple_poll_iterate) simple_poll_iterate{};

  decltype(&::avahi_client_new) client_new{};
  decltype(&::avahi_client_free) client_free{};
  decltype(&::avahi_client_errno) client_errno{};

  decltype(&::avahi_entry_group_new) entry_group_new{};
  decltype(&::avahi_entry_group_reset) entry_group_reset{};
  decltype(&::avahi_entry_group_is_empty) entry_group_is_empty{};
  decltype(&::avahi_entry_group_commit) entry_group_commit{};
  decltype(&::avahi_entry_group_add_service_strlst) entry_group_add_service_strlst{};

  decltype(&::avahi_service_browser_new) service_browser_new{};
  decltype(&::avahi_service_browser_free) service_browser_free{};

  decltype(&::avahi_service_resolver_new) service_resolver_new{};
  decltype(&::avahi_service_resolver_free) service_resolver_free{};

  decltype(&::avahi_string_list_add_pair) string_list_add_pair{};
  decltype(&::avahi_string_list_free) string_list_free{};

  static const libavahi& instance() {
    static const libavahi self;
    return self;
  }

private:
  dylib_loader library;

  libavahi()
    : library("libavahi-client.so.3")
  {
    strerror = library.symbol<decltype(&::avahi_strerror)>("avahi_strerror");

    simple_poll_new = library.symbol<decltype(&::avahi_simple_poll_new)>("avahi_simple_poll_new");
    simple_poll_get = library.symbol<decltype(&::avahi_simple_poll_get)>("avahi_simple_poll_get");
    simple_poll_wakeup = library.symbol<decltype(&::avahi_simple_poll_wakeup)>("avahi_simple_poll_wakeup");
    simple_poll_set_func = library.symbol<decltype(&::avahi_simple_poll_set_func)>("avahi_simple_poll_set_func");
    simple_poll_free = library.symbol<decltype(&::avahi_simple_poll_free)>("avahi_simple_poll_free");
    simple_poll_iterate = library.symbol<decltype(&::avahi_simple_poll_iterate)>("avahi_simple_poll_iterate");

    client_new = library.symbol<decltype(&::avahi_client_new)>("avahi_client_new");
    client_free = library.symbol<decltype(&::avahi_client_free)>("avahi_client_free");
    client_errno = library.symbol<decltype(&::avahi_client_errno)>("avahi_client_errno");

    entry_group_new = library.symbol<decltype(&::avahi_entry_group_new)>("avahi_entry_group_new");
    entry_group_reset = library.symbol<decltype(&::avahi_entry_group_reset)>("avahi_entry_group_reset");
    entry_group_is_empty = library.symbol<decltype(&::avahi_entry_group_is_empty)>("avahi_entry_group_is_empty");
    entry_group_commit = library.symbol<decltype(&::avahi_entry_group_commit)>("avahi_entry_group_commit");
    entry_group_add_service_strlst = library.symbol<decltype(&::avahi_entry_group_add_service_strlst)>("avahi_entry_group_add_service_strlst");

    service_browser_new = library.symbol<decltype(&::avahi_service_browser_new)>("avahi_service_browser_new");
    service_browser_free = library.symbol<decltype(&::avahi_service_browser_free)>("avahi_service_browser_free");

    service_resolver_new = library.symbol<decltype(&::avahi_service_resolver_new)>("avahi_service_resolver_new");
    service_resolver_free = library.symbol<decltype(&::avahi_service_resolver_free)>("avahi_service_resolver_free");

    string_list_add_pair = library.symbol<decltype(&::avahi_string_list_add_pair)>("avahi_string_list_add_pair");
    string_list_free = library.symbol<decltype(&::avahi_string_list_free)>("avahi_string_list_free");

    assert(simple_poll_new);
    assert(client_new);
    assert(simple_poll_get);
    assert(strerror);
    assert(client_free);
    assert(simple_poll_free);
    assert(simple_poll_iterate);
    assert(entry_group_reset);
    assert(entry_group_is_empty);
    assert(service_browser_new);
    assert(client_errno);
    assert(service_browser_free);
    assert(simple_poll_wakeup);
    assert(simple_poll_set_func);
    assert(service_resolver_new);
    assert(service_resolver_free);
    assert(entry_group_new);
    assert(string_list_add_pair);
    assert(entry_group_add_service_strlst);
    assert(string_list_free);
    assert(entry_group_commit);
  }
};

// A client of the Avahi daemon, with the poll that reads it
class Connection
{
  const libavahi& avahi = libavahi::instance();
public:
  // @return nullptr and the error if there is no daemon
  static std::unique_ptr< Connection > create( int& error )
  {
    std::unique_ptr< Connection > connection( new Connection );
    error = ENOMEM;
    if( !connection->_poll )
      return nullptr;

    connection->_client = connection->avahi.client_new(
        connection->avahi.simple_poll_get( connection->_poll ),
        (AvahiClientFlags)(0), _clientCBS, connection.get(), &error );
    if( !connection->_client )
      return nullptr;
    return connection;
  }

  ~Connection()
  {
    // With its groups, its browsers and its resolvers
    if( _client )
      avahi.client_free( _client );
    if( _poll )
      avahi.simple_poll_free( _poll );
  }

  Connection( const Connection& ) = delete;
  Connection& operator=( const Connection& ) = delete;

  AvahiClient* client() const { return _client; }
  AvahiSimplePoll* poll() const { return _poll; }
  bool running() const { return _state == AVAHI_CLIENT_S_RUNNING; }
  bool failed() const { return _state == AVAHI_CLIENT_FAILURE; }
  int32_t error() const { return avahi.client_errno( _client ); }

  // @return what avahi_simple_poll_iterate returns
  int iterate( const int timeout )
  {
    _iterating = true;
    const int result = avahi.simple_poll_iterate( _poll, timeout );
    _iterating = false;
    return result;
  }
  bool iterating() const { return _iterating; }

  std::function< void( AvahiClientState ) > stateChanged;

private:
  Connection() : _poll( avahi.simple_poll_new( )) {}

  static void _clientCBS( AvahiClient* client, AvahiClientState state,
                          void* self )
  {
    Connection& connection = *static_cast< Connection* >( self );
    connection._state = state;
    if( state == AVAHI_CLIENT_FAILURE )
    {
      const libavahi& avahi = connection.avahi;
      WARN << "Client failure: "
           << avahi.strerror( avahi.client_errno( client )) << std::endl;
    }
    if( connection.stateChanged )
      connection.stateChanged( state );
  }

  AvahiSimplePoll* const _poll;
  AvahiClient* _client = nullptr;
  AvahiClientState _state = AVAHI_CLIENT_CONNECTING;
  bool _iterating = false;
};

// A service that is announced, for as long as this exists.
//
// The system bus sends every client the connections and disconnections of all
// the others. A thread reads them: unread, they pile up until a blocking call
// walks through all of them.
class Announcer
{
  const libavahi& avahi = libavahi::instance();
public:
  Announcer( std::unique_ptr< Connection > connection, const std::string& type,
             const std::string& instance, const unsigned short port,
             const detail::ValueMap& record )
    : _connection( std::move( connection ))
    , _type( type )
    , _instance( instance )
    , _port( port )
    , _record( record )
  {
    _connection->stateChanged =
        [this]( const AvahiClientState state ) { _stateChanged( state ); };
    avahi.simple_poll_set_func( _connection->poll(), _unlockedPoll, &_mutex );
  }

  ~Announcer()
  {
    if( _reader.joinable( ))
    {
      {
        _reading = false;
        ScopedLock lock( _mutex );
        avahi.simple_poll_wakeup( _connection->poll( ));
      }
      _reader.join();
    }
    if( _group )
      avahi.entry_group_reset( _group );
  }

  Announcer( const Announcer& ) = delete;
  Announcer& operator=( const Announcer& ) = delete;

  servus::Result start()
  {
    ScopedLock lock( _mutex );
    if( _connection->running( ))
      _createServices();
    else
    {
      const chrono::steady_clock::time_point startTime =
          chrono::steady_clock::now();
      while( _result == servus::Result::PENDING &&
             _elapsedMilliseconds( startTime ) < ANNOUNCE_TIMEOUT )
      {
        _connection->iterate( ANNOUNCE_TIMEOUT );
      }
    }

    const servus::Result result( _result );
    _reader = std::thread( [this]
    {
      ScopedLock readerLock( _mutex );
      while( _reading && _connection->iterate( -1 ) == 0 )
        ;
    });
    return result;
  }

  void update( const detail::ValueMap& record )
  {
    ScopedLock lock( _mutex );
    _record = record;
    if( _connection->running( ))
      _createServices();
  }

  bool isAnnounced() const
  {
    ScopedLock lock( _mutex );
    return _group && !avahi.entry_group_is_empty( _group );
  }

private:
  // As avahi_threaded_poll does: the lock is not held while nothing happens
  static int _unlockedPoll( struct pollfd* fds, unsigned int count,
                            int timeout, void* mutex )
  {
    static_cast< std::mutex* >( mutex )->unlock();
    const int result = ::poll( fds, count, timeout );
    const int error = errno;
    static_cast< std::mutex* >( mutex )->lock();
    errno = error;
    return result;
  }

  void _stateChanged( const AvahiClientState state )
  {
    switch( state )
    {
      case AVAHI_CLIENT_S_RUNNING:
        _createServices();
        break;

      case AVAHI_CLIENT_FAILURE:
        _result = _connection->error();
        break;

      case AVAHI_CLIENT_S_COLLISION:
      case AVAHI_CLIENT_S_REGISTERING:
        // The host name is being established, or changes: the services are
        // announced again once the server runs.
        if( state == AVAHI_CLIENT_S_COLLISION )
          _result = EEXIST;
        if( _group )
          avahi.entry_group_reset( _group );
        break;

      case AVAHI_CLIENT_CONNECTING:
        /*nop*/;
    }
  }

  // Each call to the group waits for the daemon, with the lock held: when the
  // service is being withdrawn, the remaining ones are not made.
  void _createServices()
  {
    if( !_group )
      _group = avahi.entry_group_new( _connection->client(), _groupCBS, this );
    else
      avahi.entry_group_reset( _group );

    if( !_group )
    {
      _result = _connection->error();
      return;
    }
    if( !_reading )
      return;

    AvahiStringList* data = 0;
    for( detail::ValueMapCIter i = _record.begin(); i != _record.end(); ++i )
      data = avahi.string_list_add_pair( data, i->first.c_str(),
                                         i->second.c_str( ));

    _result = avahi.entry_group_add_service_strlst(
          _group, AVAHI_IF_UNSPEC, AVAHI_PROTO_UNSPEC,
          (AvahiPublishFlags)(0), _instance.c_str(), _type.c_str(), 0, 0,
          _port, data );

    if( data )
      avahi.string_list_free( data );

    if( _result == servus::Result::SUCCESS && _reading )
      _result = avahi.entry_group_commit( _group );
  }

  static void _groupCBS( AvahiEntryGroup*, AvahiEntryGroupState state,
                         void* self )
  {
    if( state == AVAHI_ENTRY_GROUP_COLLISION ||
        state == AVAHI_ENTRY_GROUP_FAILURE )
      static_cast< Announcer* >( self )->_result = EEXIST;
  }

  mutable std::mutex _mutex;
  const std::unique_ptr< Connection > _connection;
  AvahiEntryGroup* _group = nullptr;
  const std::string _type;
  const std::string _instance;
  const unsigned short _port;
  detail::ValueMap _record;
  int32_t _result = servus::Result::PENDING;
  std::atomic_bool _reading{ true };
  std::thread _reader;
};

// What is announced and what is browsed have a connection each: only the first
// is read by a thread, and listeners are only called from browse().
class Servus final : public detail::Servus
{
  const libavahi& avahi = libavahi::instance();
public:
  explicit Servus( const std::string& name )
    : detail::Servus( name )
  {
    int error = 0;
    _unused = Connection::create( error );
    if( !_unused )
      throw std::runtime_error(
          std::string( "Can't setup avahi client: " ) +
          avahi.strerror( error ));
  }

  static bool checkSystemServiceRunning()
  {
      try {
          // Check that we can load the DLL
          libavahi::instance();

          // Check that the avahi pid is active
          auto f = fopen("/run/avahi-daemon/pid", "r");
          if(!f)
              return false;
          fclose(f);
          return true;
      } catch(...)
      {
          return false;
      }
      return false;
  }

  std::string getClassName() const override { return "avahi"; }

  servus::Result announce( const unsigned short port,
                                   const std::string& instance ) final override
  {
    _announcer.reset();

    int error = 0;
    std::unique_ptr< Connection > connection = _connect( error );
    if( !connection )
      return servus::Result( error );

    _announcer.reset( new Announcer(
        std::move( connection ), _name,
        instance.empty() ? getHostname() : instance, port, _data ));
    return _announcer->start();
  }

  void withdraw() final override { _announcer.reset(); }

  bool isAnnounced() const final override
  {
    return _announcer && _announcer->isAnnounced();
  }

  servus::Result beginBrowsing(
      const ::servus::Interface addr ) final override
  {
    if( isBrowsing( ))
      return servus::Result( servus::Result::PENDING );

    _scope = addr;
    _instanceMap.clear();

    int error = 0;
    std::shared_ptr< Connection > connection = _connect( error );
    if( connection &&
        !avahi.service_browser_new( connection->client(), AVAHI_IF_UNSPEC,
                                    AVAHI_PROTO_UNSPEC, _name.c_str(), 0,
                                    (AvahiLookupFlags)(0), _browseCBS, this ))
    {
      error = connection->error();
      connection.reset();
    }
    if( !connection )
    {
      WARN << "Failed to create browser for " << _name << ": "
           << avahi.strerror( error ) << std::endl;
      return servus::Result( error );
    }

    _browsing = std::move( connection );
    _browserError = servus::Result::SUCCESS;
    return servus::Result( servus::Result::SUCCESS );
  }

  servus::Result browse( const int32_t timeout ) final override
  {
    // A listener may call endBrowsing(), but the poll that calls it cannot be
    // entered again. That of a client which failed would never return.
    const std::shared_ptr< Connection > connection = _browsing;
    if( !connection || connection->iterating( ))
      return servus::Result( servus::Result::POLL_ERROR );
    if( !isBrowsing( ))
      return servus::Result( _browsingError( ));

    _resolverError = servus::Result::SUCCESS;
    const chrono::steady_clock::time_point startTime =
        chrono::steady_clock::now();

    size_t nErrors = 0;
    do
    {
      if( connection->iterate( timeout ) != 0 && ++nErrors >= 10 )
        return servus::Result( servus::Result::POLL_ERROR );

      if( connection != _browsing )
        break;
      if( !isBrowsing( ))
        return servus::Result( _browsingError( ));
    }
    while( _elapsedMilliseconds( startTime ) < timeout );

    return servus::Result( _resolverError );
  }

  void endBrowsing() final override { _browsing.reset(); }

  bool isBrowsing() const final override
  {
    return _browsing && _browsingError() == servus::Result::SUCCESS;
  }

  Strings discover( const ::servus::Interface addr,
                    const unsigned browseTime ) final override
  {
    const servus::Result& result = beginBrowsing( addr );
    if( !result && result != servus::Result::PENDING )
      return getInstances();

    assert( _browsing );
    browse( browseTime );
    if( result != servus::Result::PENDING )
      endBrowsing();
    return getInstances();
  }

private:
  std::unique_ptr< Connection > _unused; //!< until the first use
  std::unique_ptr< Announcer > _announcer;
  std::shared_ptr< Connection > _browsing;
  int32_t _browserError = servus::Result::SUCCESS;
  int32_t _resolverError = servus::Result::SUCCESS;
  servus::Interface _scope = servus::Interface::IF_ALL;

  // The daemon went away, or refused the browser
  int32_t _browsingError() const
  {
    return _browsing->failed() ? _browsing->error() : _browserError;
  }

  std::unique_ptr< Connection > _connect( int& error )
  {
    if( _unused && !_unused->failed( ))
      return std::move( _unused );
    return Connection::create( error );
  }

  static void _browseCBS( AvahiServiceBrowser*, AvahiIfIndex ifIndex,
                          AvahiProtocol protocol, AvahiBrowserEvent event,
                          const char* name, const char* type,
                          const char* domain, AvahiLookupResultFlags,
                          void* servus )
  {
    ((Servus*)servus)->_browseCB( ifIndex, protocol, event, name, type,
                                  domain );
  }

  void _browseCB( const AvahiIfIndex ifIndex, const AvahiProtocol protocol,
                  const AvahiBrowserEvent event, const char* name,
                  const char* type, const char* domain )
  {
    switch( event )
    {
      case AVAHI_BROWSER_FAILURE:
        _browserError = _browsing->error();
        WARN << "Browser failure: " << avahi.strerror( _browserError )
             << std::endl;
        break;

      case AVAHI_BROWSER_NEW:
      {
        // We ignore the returned resolver object. In the callback function
        // we free it. If the browsing ends before the callback function is
        // called, the client frees the resolver for us.
        if( !avahi.service_resolver_new( _browsing->client(), ifIndex, protocol,
                                         name, type, domain, AVAHI_PROTO_UNSPEC,
                                         (AvahiLookupFlags)(0),
                                         _resolveCBS, this ))
        {
          _resolverError = _browsing->error();
          WARN << "Error creating resolver: "
               << avahi.strerror( _resolverError ) << std::endl;
        }
        break;
      }

      case AVAHI_BROWSER_REMOVE:
      {
        _instanceMap.erase( name );
        _notify( &Listener::instanceRemoved, name );
        break;
      }

      case AVAHI_BROWSER_ALL_FOR_NOW:
      case AVAHI_BROWSER_CACHE_EXHAUSTED:
        break;
    }
  }

  static void _resolveCBS( AvahiServiceResolver* resolver,
                           AvahiIfIndex, AvahiProtocol,
                           AvahiResolverEvent event, const char* name,
                           const char*, const char*,
                           const char* host, const AvahiAddress* addr,
                           uint16_t port, AvahiStringList *txt,
                           AvahiLookupResultFlags flags, void* servus )
  {
    Servus& self = *(Servus*)servus;
    // If browsing through the local interface,
    // consider only the local instances
    if( self._scope != servus::Interface::IF_LOCAL ||
        ( flags & AVAHI_LOOKUP_RESULT_LOCAL ))
      self._resolveCB( event, name, host, addr, port, txt );

    self.avahi.service_resolver_free( resolver );
  }

  void _resolveCB( const AvahiResolverEvent event, const char* name,
                   const char* host, const AvahiAddress* addr, uint16_t port,
                   AvahiStringList *txt )
  {
    switch( event )
    {
      case AVAHI_RESOLVER_FAILURE:
        WARN << "Resolver error: " << avahi.strerror( _browsing->error( ))
             << std::endl;
        break;

      case AVAHI_RESOLVER_FOUND:
      {
        detail::ValueMap& values = _instanceMap[ name ];
        if(addr->proto == AVAHI_PROTO_INET)
        {
          values[ "servus_proto" ] = "ipv4";

          struct in_addr ip_addr;
          ip_addr.s_addr = addr->data.ipv4.address;
          values[ "servus_ip" ] = inet_ntoa(ip_addr);
        }
        else if(addr->proto == AVAHI_PROTO_INET6)
        {
          values[ "servus_proto" ] = "ipv6";
          /*
          values[ "servus_ip" ] = addr->data.ipv6.address;
          struct in_addr ip_addr;
          ip_addr.s_addr = addr->data.ipv6.address;
          values[ "servus_ip" ] = inet_ntop(addr);
          */
        }

        values[ "servus_host" ] = host;
        values[ "servus_port" ] = std::to_string((int)port);
        for( ; txt; txt = txt->next )
        {
          const std::string entry(
                reinterpret_cast< const char* >( txt->text ),
                txt->size );
          const size_t pos = entry.find_first_of( "=" );
          const std::string key = entry.substr( 0, pos );
          const std::string value = entry.substr( pos + 1 );
          values[ key ] = value;
        }
        _notify( &Listener::instanceAdded, name );
      } break;
    }
  }

  void _updateRecord() final override
  {
    if( _announcer )
      _announcer->update( _data );
  }
};

}
}
