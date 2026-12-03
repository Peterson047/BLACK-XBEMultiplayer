#include "net/tdm/tls_transport.h"
#include "net/tdm/socket_compat.h"

#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/x509.h>
#ifndef _WIN32
#include <pthread.h>
#include <signal.h>
#endif
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <limits>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

namespace net::tdm::tls {
namespace {
using Clock=std::chrono::steady_clock;
constexpr size_t kPeers=10,kEvents=256,kTerminalReserve=10,kCommands=256,kOutput=64*1024;
struct Socket {
    NativeSocket fd=kInvalidSocket;
    ~Socket(){if(fd!=kInvalidSocket)CloseSocket(fd);}
};
struct Peer {
    TransportId id=0;NativeSocket fd=kInvalidSocket;SSL* ssl=nullptr;
    PrincipalId principal;
    bool connected=false,dead=false,closing=false,want_write=false;
    Clock::time_point accepted=Clock::now(),close_deadline;
    gameplay::Reader reader;
    std::deque<gameplay::Encoded> output;
    size_t offset=0;
    ~Peer(){if(ssl)SSL_free(ssl);if(fd!=kInvalidSocket)CloseSocket(fd);}
};
PrincipalId Principal(SSL* ssl) {
    PrincipalId id;
    X509* certificate=SSL_get1_peer_certificate(ssl);
    if(!certificate)return id;
    if(SSL_get_verify_result(ssl)==X509_V_OK) {
        EVP_PKEY* key=X509_get0_pubkey(certificate);
        unsigned char* der=nullptr;
        const int length=key?i2d_PUBKEY(key,&der):0;
        unsigned int digest_size=0;
        if(length<=0 || EVP_Digest(der,size_t(length),id.bytes.data(),&digest_size,EVP_sha256(),nullptr)!=1 || digest_size!=id.bytes.size())id={};
        OPENSSL_free(der);
    }
    X509_free(certificate);return id;
}
}
struct Server::Impl {
    explicit Impl(Options value):options(std::move(value)){}
    Options options;
    std::mutex mutex;
    std::condition_variable ready;
    std::thread worker;
    std::atomic<bool> stopping{false};
    bool startup_ready=false,startup_ok=false,running=false;
    std::string startup_error;
    uint16_t port=0;
    TransportId last_id=0; // Never resets if this transport object restarts.
    size_t terminal_reservations=0;
    std::deque<Event> events;
    struct Command {TransportId id;gameplay::Encoded encoded;};
    std::deque<Command> commands;
    struct SharedPeer {size_t pending=0;bool closing=false;PrincipalId principal;};
    std::map<TransportId,SharedPeer> live;

    void Startup(bool success,const char* message,uint16_t bound=0) {
        std::lock_guard lock(mutex);
        startup_ok=success;startup_error=message;port=bound;running=success;startup_ready=true;ready.notify_all();
    }
    bool Publish(Peer& peer,EventKind kind,const gameplay::Frame& frame={}) {
        std::lock_guard lock(mutex);
        if(kind==EventKind::Connected) {
            // Reserve the matching terminal before publishing Connected. Old
            // unread terminal events count against the same fixed total bound.
            if(events.size()>=kEvents || events.size()+terminal_reservations+2>kEvents+kTerminalReserve)return false;
            ++terminal_reservations;live.emplace(peer.id,SharedPeer{0,false,peer.principal});
        } else if(kind==EventKind::Frame) {
            if(events.size()>=kEvents || events.size()+terminal_reservations+1>kEvents+kTerminalReserve)return false;
        } else {
            if(!peer.connected)return true;
            --terminal_reservations;live.erase(peer.id);
        }
        events.push_back({kind,peer.id,peer.principal,frame});return true;
    }
    void Written(TransportId id,size_t count) {
        std::lock_guard lock(mutex);
        const auto found=live.find(id);if(found!=live.end())found->second.pending-=count;
    }
    void Commands(std::vector<std::unique_ptr<Peer>>& peers) {
        std::deque<Command> pending;
        {
            std::lock_guard lock(mutex);pending.swap(commands);
            for(auto& peer:peers) {
                const auto found=live.find(peer->id);
                if(found!=live.end()&&found->second.closing&&!peer->closing) {
                    peer->closing=true;peer->close_deadline=Clock::now()+std::chrono::seconds(1);
                }
            }
        }
        for(auto& command:pending)for(auto& peer:peers)if(peer->id==command.id&&!peer->dead) {
            peer->output.push_back(std::move(command.encoded));break;
        }
    }
    bool Retry(Peer& peer,int result) {
        const int error=SSL_get_error(peer.ssl,result);
        if(error==SSL_ERROR_WANT_READ || error==SSL_ERROR_WANT_WRITE){peer.want_write=error==SSL_ERROR_WANT_WRITE;return true;}
        peer.dead=true;return false;
    }
    void Service(Peer& peer) {
        if(!peer.connected) {
            if(Clock::now()-peer.accepted>std::chrono::seconds(3)){peer.dead=true;return;}
            ERR_clear_error();
            const int result=SSL_accept(peer.ssl);
            if(result!=1){Retry(peer,result);return;}
            peer.principal=Principal(peer.ssl);
            if(!peer.principal.Valid()||!Publish(peer,EventKind::Connected)){peer.dead=true;return;}
            peer.connected=true;peer.want_write=false;
        }
        if(peer.closing && (peer.output.empty() || Clock::now()>=peer.close_deadline)){peer.dead=true;return;}
        for(unsigned step=0;step<16&&!peer.output.empty();++step) {
            const auto& encoded=peer.output.front();size_t written=0;
            ERR_clear_error();
            const int result=SSL_write_ex(peer.ssl,encoded.bytes.data()+peer.offset,encoded.size-peer.offset,&written);
            if(result!=1){Retry(peer,result);break;}
            peer.want_write=false;peer.offset+=written;Written(peer.id,written);
            if(peer.offset==encoded.size){peer.output.pop_front();peer.offset=0;}
        }
        if(peer.dead||peer.closing)return;
        for(unsigned step=0;step<16;++step) {
            std::array<uint8_t,4096> bytes;size_t count=0;
            ERR_clear_error();
            const int result=SSL_read_ex(peer.ssl,bytes.data(),bytes.size(),&count);
            if(result!=1){Retry(peer,result);break;}
            peer.want_write=false;
            std::span<const uint8_t> remaining(bytes.data(),count);
            while(!remaining.empty()) {
                const auto decoded=peer.reader.Feed(remaining);remaining=remaining.subspan(decoded.consumed);
                if(decoded.rejected || (decoded.frame&&!Publish(peer,EventKind::Frame,*decoded.frame))) {peer.dead=true;return;}
            }
        }
    }
    void Run() {
#ifndef _WIN32
        // OpenSSL writes to sockets without MSG_NOSIGNAL. Block SIGPIPE only
        // on this worker, preserving the embedding application's signal policy.
        sigset_t blocked;sigemptyset(&blocked);sigaddset(&blocked,SIGPIPE);
        pthread_sigmask(SIG_BLOCK,&blocked,nullptr);
#endif
        if(!StartSockets()){Startup(false,"socket subsystem startup failed");return;}
        // All sockets and SSL objects are created, used and destroyed here.
        std::unique_ptr<SSL_CTX,decltype(&SSL_CTX_free)> context(SSL_CTX_new(TLS_server_method()),SSL_CTX_free);
        if(!context || SSL_CTX_set_min_proto_version(context.get(),TLS1_3_VERSION)!=1 ||
           SSL_CTX_set_max_proto_version(context.get(),TLS1_3_VERSION)!=1 ||
           SSL_CTX_load_verify_locations(context.get(),options.ca.c_str(),nullptr)!=1 ||
           SSL_CTX_use_certificate_chain_file(context.get(),options.certificate.c_str())!=1 ||
           SSL_CTX_use_PrivateKey_file(context.get(),options.private_key.c_str(),SSL_FILETYPE_PEM)!=1 ||
           SSL_CTX_check_private_key(context.get())!=1) {Startup(false,"TLS credential/context setup failed");return;}
        SSL_CTX_set_verify(context.get(),SSL_VERIFY_PEER|SSL_VERIFY_FAIL_IF_NO_PEER_CERT,nullptr);
        SSL_CTX_set_session_cache_mode(context.get(),SSL_SESS_CACHE_OFF);SSL_CTX_set_num_tickets(context.get(),0);
        SSL_CTX_set_mode(context.get(),SSL_MODE_ENABLE_PARTIAL_WRITE|SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
        Socket listener;listener.fd=socket(AF_INET,SOCK_STREAM,0);
        sockaddr_in address{};address.sin_family=AF_INET;address.sin_port=htons(options.port);
        if(listener.fd==kInvalidSocket || inet_pton(AF_INET,options.bind_address.c_str(),&address.sin_addr)!=1 || !Nonblocking(listener.fd) ||
           bind(listener.fd,reinterpret_cast<sockaddr*>(&address),sizeof address)<0 || listen(listener.fd,int(kPeers))<0) {
            Startup(false,"listen/bind setup failed");return;
        }
        socklen_t length=sizeof address;
        if(getsockname(listener.fd,reinterpret_cast<sockaddr*>(&address),&length)<0){Startup(false,"bound port lookup failed");return;}
        Startup(true,"",ntohs(address.sin_port));
        std::vector<std::unique_ptr<Peer>> peers;
        while(!stopping.load()) {
            Commands(peers);
            std::vector<PollFd> fds{{listener.fd,POLLIN,0}};
            for(const auto& peer:peers)fds.push_back({peer->fd,short(POLLIN|((peer->want_write||!peer->output.empty())?POLLOUT:0)),0});
            // Qualified: inside Impl, unqualified Poll finds the enclosing Server::Poll() (the
            // public event-queue API) before the free socket_compat.h Poll() meant here.
            const int result=net::tdm::Poll(fds.data(),fds.size(),20);
            if(result<0&&LastError()!=kInterrupted)break;
            if(result>0 && (fds[0].revents&POLLIN))for(unsigned i=0;i<16;++i) {
                const NativeSocket fd=accept(listener.fd,nullptr,nullptr);if(fd==kInvalidSocket)break;
                if(peers.size()>=kPeers || last_id==std::numeric_limits<uint64_t>::max() || !Nonblocking(fd)){CloseSocket(fd);continue;}
                auto peer=std::make_unique<Peer>();peer->fd=fd;peer->id=++last_id;peer->ssl=SSL_new(context.get());
                if(!peer->ssl || SSL_set_fd(peer->ssl,static_cast<int>(fd))!=1)continue;
                peers.push_back(std::move(peer));
            }
            // Newly accepted peers have no poll result yet; nonblocking calls
            // are safe and also progress SSL-internal buffered records.
            for(auto& peer:peers)if(!peer->dead)Service(*peer);
            for(auto it=peers.begin();it!=peers.end();) {
                if((*it)->dead){Publish(**it,EventKind::Disconnected);it=peers.erase(it);}else ++it;
            }
        }
        for(auto& peer:peers)Publish(*peer,EventKind::Disconnected);
        std::lock_guard lock(mutex);running=false;live.clear();commands.clear();
    }
};
Server::Server(Options options):impl_(std::make_unique<Impl>(std::move(options))){}
Server::~Server(){Stop();}
bool Server::Start(std::string& error) {
    if(impl_->worker.joinable()){error="transport already started";return false;}
    {
        std::lock_guard lock(impl_->mutex);impl_->stopping=false;impl_->startup_ready=false;impl_->startup_ok=false;
    }
    impl_->worker=std::thread([this]{
        try{impl_->Run();}catch(...){
            std::lock_guard lock(impl_->mutex);
            if(!impl_->startup_ready){impl_->startup_ready=true;impl_->startup_error="transport worker failed";impl_->ready.notify_all();}
            // Socket/SSL RAII has already unwound. Every announced peer still
            // owns one reserved terminal slot, including on worker failure.
            for(const auto& [id,peer]:impl_->live) {
                impl_->events.push_back({EventKind::Disconnected,id,peer.principal,{}});
                --impl_->terminal_reservations;
            }
            impl_->live.clear();impl_->commands.clear();impl_->running=false;
        }
    });
    std::unique_lock lock(impl_->mutex);impl_->ready.wait(lock,[this]{return impl_->startup_ready;});
    error=impl_->startup_error;return impl_->startup_ok;
}
void Server::Stop(){impl_->stopping=true;if(impl_->worker.joinable())impl_->worker.join();}
std::optional<Event> Server::Poll(){std::lock_guard lock(impl_->mutex);if(impl_->events.empty())return {};auto event=impl_->events.front();impl_->events.pop_front();return event;}
bool Server::Send(TransportId id,const gameplay::Encoded& encoded) {
    if(encoded.size<8||encoded.size>encoded.bytes.size())return false;
    std::lock_guard lock(impl_->mutex);const auto found=impl_->live.find(id);
    if(!impl_->running||found==impl_->live.end()||found->second.closing||impl_->commands.size()>=kCommands||found->second.pending+encoded.size>kOutput)return false;
    found->second.pending+=encoded.size;impl_->commands.push_back({id,encoded});return true;
}
void Server::Close(TransportId id){std::lock_guard lock(impl_->mutex);const auto found=impl_->live.find(id);if(found!=impl_->live.end())found->second.closing=true;}
uint16_t Server::Port()const{std::lock_guard lock(impl_->mutex);return impl_->port;}
}
