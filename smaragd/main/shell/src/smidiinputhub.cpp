#include "app/shell/smidiinputhub.h"

#include "app/shell/ssettings.h"
#include "tw/core/twlog.h"
#include "tw/devices/keyboard_midi.h"

namespace {

/// The one spelling of the computer keyboard's port name.
const QString kKeyboard = QStringLiteral( "keyboard" );

/// The backend's spelling of "whatever the system calls its first input".
const QString kDefault = QStringLiteral( "default" );

/// Is `id` one of the ports in `list`? "default" names no port of its own, so
/// it is there whenever ANY port is (each backend's open("default") takes the
/// first one, or - ALSA - subscribes to nothing at all).
bool listed( const std::vector<audio::MidiPortInfo> &list, const QString &id )
{
    if( id == kDefault ) return !list.empty();
    for( const audio::MidiPortInfo &p : list )
        if( QString::fromStdString( p.id ) == id ) return true;
    return false;
}

/// The list's name for `id`, or empty when it is not listed.
QString nameOf( const std::vector<audio::MidiPortInfo> &list, const QString &id )
{
    for( const audio::MidiPortInfo &p : list )
        if( QString::fromStdString( p.id ) == id ) return QString::fromStdString( p.name );
    return QString();
}

bool sameList( const std::vector<audio::MidiPortInfo> &a,
               const std::vector<audio::MidiPortInfo> &b )
{
    if( a.size() != b.size() ) return false;
    for( std::size_t i = 0; i < a.size(); ++i )
        if( a[i].id != b[i].id || a[i].name != b[i].name ) return false;
    return true;
}

}  // namespace

SMidiInputHub::SMidiInputHub()
{
    // THE PROBE FIRST, AND THE ORDER IS LOAD-BEARING. `CaptureMidiInput`
    // registers the most recently CONSTRUCTED instance as the one
    // `CaptureMidiInput::active()` returns, which is the port `midi-in-event`
    // injects into. Constructing the probe here - before any listening port -
    // means a listening port is always the newer one, so a headless case's
    // injections reach the port the live lane is draining rather than an
    // unopened probe. The same argument SMidiOutPump makes for probeOut_.
    probe_ = audio::createMidiInput();
    // The poll's baseline (QBX-386): the list as it stands at startup, so the
    // first tick reports a CHANGE only when something actually moved.
    if( probe_ ) lastList_ = probe_->listPorts();

    // THE COMPUTER KEYBOARD IS OPENED EAGERLY (design D9). It is in-process,
    // so it costs nothing, and the piano-roll dock has to be able to play it
    // whether or not any track has ever been armed - a key press with nothing
    // listening is still a key press, and `KeyboardMidiInput::active()` has to
    // find an OPEN port for it.
    auto kb = std::make_unique<Port>();
    kb->input = audio::createMidiInput( "keyboard" );
    if( kb->input ) {
        kb->fanout = std::make_unique<audio::MidiInFanout>();
        kb->input->setCallback( kb->fanout->callback() );
        kb->input->open( audio::KeyboardMidiInput::kPortId );
        kb->deviceId = kKeyboard;
        kb->live     = true;
        ports_[kKeyboard] = std::move( kb );
    }
}

SMidiInputHub::~SMidiInputHub()
{
    // Order: drop the CALLBACK before the fanout, or a device thread already
    // inside onMessage() would touch a destroyed one. close() is what stops
    // the thread; setCallback(nullptr) is the belt to that brace.
    for( auto &kv : ports_ ) {
        Port *p = kv.second.get();
        if( !p || !p->input ) continue;
        p->input->setCallback( nullptr );
        p->input->close();
    }
    ports_.clear();
}

QString SMidiInputHub::resolveIn( const QString &portName,
                                  const std::vector<audio::MidiPortInfo> &list ) const
{
    if( portName.isEmpty() ) return kDefault;
    if( portName == kKeyboard ) return QString::fromUtf8( audio::KeyboardMidiInput::kPortId );

    const QString mapped = SSettings::instance().midiInputPortId( portName );
    if( !mapped.isEmpty() ) return mapped;

    for( const audio::MidiPortInfo &p : list ) {
        const QString id   = QString::fromStdString( p.id );
        const QString name = QString::fromStdString( p.name );
        if( name.compare( portName, Qt::CaseInsensitive ) == 0
            || id.compare( portName, Qt::CaseInsensitive ) == 0 )
            return id;
    }
    return portName;
}

QString SMidiInputHub::resolvePortId( const QString &portName ) const
{
    return resolveIn( portName, probe_ ? probe_->listPorts()
                                       : std::vector<audio::MidiPortInfo>() );
}

QString SMidiInputHub::candidateId( const QString &key, const Port &p,
                                    const std::vector<audio::MidiPortInfo> &list ) const
{
    const QString id = resolveIn( key, list );
    if( listed( list, id ) ) return id;
    // A DEVICE THAT CAME BACK UNDER A NEW ID. ALSA numbers a replugged device's
    // client afresh, WinMM renumbers every device after the one that left, and
    // a port keyed by an id (the Options selection stores ids) would then never
    // resolve again. The name the device had when it was open is the anchor.
    if( !p.deviceName.isEmpty() )
        for( const audio::MidiPortInfo &i : list )
            if( QString::fromStdString( i.name ) == p.deviceName )
                return QString::fromStdString( i.id );
    return QString();
}

bool SMidiInputHub::tryOpen( const QString &key, Port &p, const QString &id,
                             const std::vector<audio::MidiPortInfo> &list )
{
    if( !p.input ) return false;
    const bool again = p.everOpened;
    p.deviceId = id;
    if( p.input->open( id.toStdString() ) != 0 ) {
        // close() too: a backend may have half-opened (ALSA keeps the client
        // it made for a subscription that failed), and a port the hub
        // considers shut must hold nothing.
        p.input->close();
        p.live = false;
        if( !p.failureLogged ) {
            p.failureLogged = true;
            TW_LOGW( "shell", "[LIVE] MIDI input port '%s' (id '%s') would not open; "
                              "it is retried while it is listed",
                     key.toStdString().c_str(), id.toStdString().c_str() );
        }
        return false;
    }
    p.live          = true;
    p.everOpened    = true;
    p.failureLogged = false;
    const QString name = nameOf( list, id );
    if( !name.isEmpty() ) p.deviceName = name;
    TW_LOGI( "shell", "[LIVE] MIDI input %s: backend=%s port='%s' id='%s'",
             again ? "re-opened" : "open", p.input->backendName(),
             key.toStdString().c_str(), id.toStdString().c_str() );
    return true;
}

SMidiInputHub::Port *SMidiInputHub::portFor( const QString &portName )
{
    const QString key = portName.isEmpty() ? kDefault : portName;
    auto it = ports_.find( key );
    if( it != ports_.end() ) {
        Port *p = it->second.get();
        if( p->live ) return p;
        // RETRYABLE (QBX-386, shell inv. 95). This used to be a `failed_` list
        // that refused the name for the rest of the process, so a controller
        // plugged in after the arm stayed dead until a restart. Every attach
        // asks again - but only when the device is LISTED: a name no device
        // answers to (a project from another machine) would otherwise make
        // and drop a sequencer client on every refresh. Its arrival is the
        // poll's to notice.
        if( !p->input || key == kKeyboard ) return nullptr;
        const std::vector<audio::MidiPortInfo> list = probe_ ? probe_->listPorts()
                                                             : std::vector<audio::MidiPortInfo>();
        const QString id = candidateId( key, *p, list );
        if( !id.isEmpty() ) tryOpen( key, *p, id, list );
        return p->live ? p : nullptr;
    }

    // A NEW PORT IS KEPT WHETHER OR NOT IT OPENS: its fan-out is where every
    // consumer's sink will live, and the poll has to know it is wanted.
    auto port = std::make_unique<Port>();
    port->input = ( key == kKeyboard ) ? audio::createMidiInput( "keyboard" )
                                       : audio::createMidiInput();
    Port *raw = port.get();
    ports_[key] = std::move( port );
    if( !raw->input ) {
        raw->failureLogged = true;
        TW_LOGW( "shell", "[LIVE] no MIDI input backend for port '%s'",
                 key.toStdString().c_str() );
        return nullptr;
    }
    raw->fanout = std::make_unique<audio::MidiInFanout>();
    // The callback goes on BEFORE open(), which is the rule MidiInput states:
    // setting it while open races the device thread by definition. It stays
    // on across every close and re-open: the fan-out outlives the device.
    raw->input->setCallback( raw->fanout->callback() );
    const std::vector<audio::MidiPortInfo> list = probe_ ? probe_->listPorts()
                                                         : std::vector<audio::MidiPortInfo>();
    // The FIRST open is always attempted, listed or not: a backend may open a
    // name its own list does not spell (WinMM by index, "default" anywhere).
    tryOpen( key, *raw, resolveIn( key, list ), list );
    return raw->live ? raw : nullptr;
}

SMidiInputHub::PollResult SMidiInputHub::poll()
{
    PollResult r;
    const std::vector<audio::MidiPortInfo> list = probe_ ? probe_->listPorts()
                                                         : std::vector<audio::MidiPortInfo>();
    r.listChanged = !sameList( list, lastList_ );
    lastList_     = list;

    for( auto &kv : ports_ ) {
        const QString &key = kv.first;
        Port *p = kv.second.get();
        if( !p || !p->input || key == kKeyboard ) continue;

        if( p->live ) {
            // GONE: the device left the list, or the backend says the
            // connection behind the open port is dead (ALSA: the subscription
            // went with the device, even when it came back at the same
            // client:port before this tick looked). The port is CLOSED, the
            // fan-out and every sink on it stay: the consumers keep their
            // rings, and a re-open below feeds them again.
            const bool there = p->input->isConnected()
                && ( p->deviceName.isEmpty()
                     || nameOf( list, p->deviceId ) == p->deviceName );
            if( there ) continue;
            p->input->close();
            p->live          = false;
            p->failureLogged = true;   // the "went away" line says it all
            TW_LOGW( "shell", "[LIVE] MIDI input port '%s' (id '%s') went away; "
                              "it re-opens when the device is back",
                     key.toStdString().c_str(), p->deviceId.toStdString().c_str() );
            r.gone << key;
            // ...and falls through: a device replugged faster than one tick
            // is listed again already, and is re-opened in the same tick.
        }

        const QString id = candidateId( key, *p, list );
        if( id.isEmpty() ) continue;
        if( tryOpen( key, *p, id, list ) ) r.back << key;
    }
    return r;
}

audio::MidiInFanout *SMidiInputHub::fanoutFor( const QString &portName )
{
    Port *p = portFor( portName );
    return p ? p->fanout.get() : nullptr;
}

bool SMidiInputHub::isOpen( const QString &portName ) const
{
    const QString key = portName.isEmpty() ? kDefault : portName;
    auto it = ports_.find( key );
    return it != ports_.end() && it->second->live;
}

audio::MidiInFanout::Sink *SMidiInputHub::recorderSink( const QString &portName )
{
    Port *p = portFor( portName );
    if( !p || !p->fanout ) return nullptr;
    if( !p->recorder )
        p->recorder = p->fanout->acquire( 0xFFFF, "midi recorder" );
    return p->recorder;
}

std::vector<audio::MidiPortInfo> SMidiInputHub::listPorts() const
{
    std::vector<audio::MidiPortInfo> out;
    // The keyboard FIRST: it is the port that always exists, and a user
    // scanning the list for something to play should find it without hunting.
    out.push_back( audio::MidiPortInfo{ audio::KeyboardMidiInput::kPortId,
                                        audio::KeyboardMidiInput::kPortName,
                                        false } );
    if( probe_ )
        for( const audio::MidiPortInfo &p : probe_->listPorts() )
            out.push_back( p );
    return out;
}

QString SMidiInputHub::describe() const
{
    QStringList parts;
    for( const auto &kv : ports_ ) {
        const Port *p = kv.second.get();
        if( !p ) continue;
        parts << QStringLiteral( "port=%1 open=%2 msgs=%3 thru=%4" )
                     .arg( kv.first )
                     .arg( p->live ? 1 : 0 )
                     .arg( p->fanout ? (qulonglong) p->fanout->messages() : 0ull )
                     .arg( p->fanout ? (qulonglong) p->fanout->thruSent() : 0ull );
    }
    return parts.join( QStringLiteral( " " ) );
}
