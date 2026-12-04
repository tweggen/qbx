#ifndef _SVAULT_H_
#define _SVAULT_H_

#include <QObject>
#include <QString>

#include <functional>

// THE USER VAULT'S OWNER (plan 59 V0, QBX-356).
//
// The vault is ONE folder of the user's own, moved between devices by whatever
// sync tool they already run (plan 59 D1). V0 answers only "is there a vault,
// where is it, and which one is it"; nothing indexes, references or roams yet.
// Later milestones hang off this object: the per-machine index (V1, QBX-357)
// and the roaming preference groups (V6, QBX-358) listen to changed() and read
// root() -- they do not resolve the location themselves.
//
// WHERE IT IS (plan 59 §3.1). In this order:
//
//   SMARAGD_VAULT_DIR=off     DISABLED: no vault, and none is ever asked for.
//   SMARAGD_VAULT_DIR=<dir>   that folder, created if missing. For tests, in
//                             the pattern of SMARAGD_SIDECAR_DIR and
//                             SMARAGD_PLUGIN_CACHE_DIR, and it WINS over the
//                             INI: the knob exists so a suite can isolate its
//                             processes, and the INI winning would defeat it.
//   INI `vault/path`          the folder the user CONFIRMED (SOpt::VaultPath),
//                             a MACHINE fact: the same vault sits at different
//                             paths on different devices. It is opened, never
//                             created: a configured folder that is missing at
//                             startup (an unmounted drive, a sync client not
//                             yet run) makes the vault UNAVAILABLE, and nothing
//                             is created there until the user chooses it
//                             again. Recreating it silently would mint a second
//                             vault id at a path that may come back with the
//                             first.
//   none                      ABSENT. The first time something needs the
//                             vault it calls request(), which ASKS (§8.1).
//
// THE SKELETON (plan 59 §3.2, §3.11). `.vault/id` is a random UUID written
// EXACTLY ONCE and never rewritten; `.vault/format` is "1", written when it is
// missing and otherwise left alone (a sync tool must see no write qbx did not
// need). Both through QSaveFile. A folder that already has `.vault/id` is
// ADOPTED AS IS -- the second device of a synced vault -- whatever else it
// holds. qbx writes nothing else in V0.
//
// WITH NO VAULT, NOTHING CHANGES (plan 59 inv. 9): init() with nothing
// configured touches no file and creates no folder.
//
// GUI-thread only. A singleton like SSettings, because a vault is per process
// and per user, not per project or per window.
class SVault : public QObject
{
    Q_OBJECT
public:
    enum class State {
        Absent,       // nothing configured; request() would ask
        Disabled,     // SMARAGD_VAULT_DIR=off
        Unavailable,  // configured, but cannot be opened (see reason())
        Present       // open: root(), id() and format() answer
    };
    enum class Source {
        None,         // nothing names a folder
        Env,          // SMARAGD_VAULT_DIR
        Settings      // the INI's vault/path
    };

    static SVault &instance();

    // Resolves the location (env, then INI) and opens it. Called once by
    // SApplication's constructor; calling it again re-resolves from scratch,
    // as a fresh start would.
    void init();

    State   state() const  { return state_; }
    bool    isPresent() const { return state_ == State::Present; }
    Source  source() const { return source_; }
    // The folder, absolute and cleaned. Set whenever a folder is NAMED, also
    // when it is Unavailable (so the UI can say which one is missing).
    QString root() const   { return root_; }
    // The vault id, trimmed, as `.vault/id` holds it. Empty unless Present.
    QString id() const     { return id_; }
    // `.vault/format`'s number; 0 unless Present.
    int     format() const { return format_; }
    // Why the vault is Unavailable (or the last refusal), for the UI and logs.
    QString reason() const { return reason_; }
    // Whether SMARAGD_VAULT_DIR is set at all (a path or `off`; Disabled is
    // always Source::Env): then the environment owns the location and
    // choose()/forget() refuse.
    bool    envOwnsLocation() const { return source_ == Source::Env; }

    // What the first-use dialog proposes: `<Documents>/<product name> Vault`,
    // the name READ from applicationDisplayName() (plan 51), or the configured
    // folder when that one is Unavailable.
    QString proposedRoot() const;

    // THE USER'S CONFIRMED CHOICE (the first-use dialog's OK, Options ->
    // Vault -> Choose). Creates the folder if missing, or adopts it, and only
    // then stores it as `vault/path`. Returns an empty string on success,
    // otherwise why it was refused -- nothing is stored then, and an open
    // vault stays open. Refused while the environment owns the location.
    QString choose( const QString &path );
    // Options -> Vault -> Forget: removes `vault/path`. Touches NO file: the
    // folder and everything in it stay. Refused while the environment owns
    // the location. Returns an empty string on success.
    QString forget();

    // "Something needs the vault" (plan 59 §8.1). Present: true at once.
    // Disabled: false, nothing asked. Otherwise `ask` is called with the
    // proposal; only a YES that names a folder goes on to choose(). The UI
    // half -- the dialog, and its headless NO -- is SVaultDialog::request()
    // (servicesui), which is what callers use; this split keeps the policy
    // testable without a widget.
    using AskFn = std::function<bool( const QString &proposal, QString *chosen )>;
    bool request( const AskFn &ask );
    // The question itself, for request() and for Options -> Vault -> Choose
    // (which asks even when a vault is open, proposing the current folder):
    // calls `ask` with `proposal`, counts the ask (and a decline), and hands a
    // confirmed folder to choose(). `*confirmed` says whether the user said
    // yes, so the UI can tell "declined" from "confirmed but refused" (then
    // reason() says why). Returns whether the choice was taken.
    bool askAndChoose( const AskFn &ask, const QString &proposal,
                       bool *confirmed = nullptr );

    // Counters for the gates, per process (plan 59 §3.11's "written exactly
    // once" is a claim about WRITES, which a byte compare alone cannot see):
    // folders created, `.vault/id` and `.vault/format` writes, and how often
    // request() asked and was declined.
    int dirsCreated() const  { return dirsCreated_; }
    int idWrites() const     { return idWrites_; }
    int formatWrites() const { return formatWrites_; }
    int asks() const         { return asks_; }
    int declines() const     { return declines_; }

    // `state=..|source=..|root=..|id=..|idValid=..|format=..|configured=..|
    // created=..|idWrites=..|formatWrites=..|asks=..|declined=..|reason=..|
    // proposal=..`. For assert-vault; never parsed by production code. Fields
    // are APPENDED, never inserted.
    QString describe() const;

    static QString stateName( State s );
    static QString sourceName( Source s );

signals:
    // The state, root or id changed. V1's index and V6's preference groups
    // re-bind on it.
    void changed();

private:
    SVault() = default;
    // Opens `root`: creates the folder when `mayCreate`, adopts an existing
    // `.vault/id` or writes a new one, writes a missing `.vault/format`.
    // Returns an empty string on success, else the reason.
    QString open_( const QString &root, bool mayCreate, QString *id,
                   int *format );
    void    set_( State s, Source src, const QString &root, const QString &id,
                  int format, const QString &reason );

    State   state_  = State::Absent;
    Source  source_ = Source::None;
    QString root_;
    QString id_;
    int     format_ = 0;
    QString reason_;

    int dirsCreated_  = 0;
    int idWrites_     = 0;
    int formatWrites_ = 0;
    int asks_         = 0;
    int declines_     = 0;
};

#endif
