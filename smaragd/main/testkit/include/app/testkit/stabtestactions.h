#ifndef STABTESTACTIONS_H
#define STABTESTACTIONS_H

#include "app/actions/saction.h"
#include <QString>

// <assert-tab-set names="Arrangement" active="Arrangement"/>
//
// The view shell's tab labels, IN ORDER, and which one is active
// (proposal 09 §2). Order matters here, unlike assert-arrangements: the whole
// contract of the shell is that the master is tab 0 and stays there.
//
// `names` may be given as empty to assert there are no tabs at all; `active`
// is checked only when non-empty.
class SAssertTabSetAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "assert-tab-set" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;
    QStringList knownAttributes() const override
    { return { QStringLiteral("names"), QStringLiteral("active") }; }

private:
    QString names_;
    QString active_;
    bool    namesGiven_ = false;
};

// <assert-selection paths="Drums:0,0;Drums:0,1"/>
//
// The ACTIVE root's selection, as root-qualified index paths, SEMICOLON
// separated (a single path is already comma separated). An empty `paths`
// asserts the active root has nothing selected.
//
// It reads the ACTIVE list deliberately: proposal 09 §3's property is that the
// active tab's selection is the app-wide one, so a case switches tabs and
// asserts what the app would now act on.
class SAssertSelectionAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "assert-selection" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;
    QStringList knownAttributes() const override
    { return { QStringLiteral("paths"), QStringLiteral("root"),
               QStringLiteral("count") }; }
private:
    QString paths_;
    // `root` reads ONE NAMED root's list instead of the active one, and
    // `count` asserts its SIZE without converting the links to paths.
    // Both exist for QBX-230, whose claim is about a root that is NOT active:
    // a size is answerable from pointer values alone, while a path conversion
    // dereferences every link -- which is undefined behaviour on exactly the
    // stale entry the gate is there to catch, so it could never be the oracle.
    QString root_;
    bool    hasRoot_  = false;
    int     count_    = 0;
    bool    hasCount_ = false;
};

// <assert-view-playhead root="Drums" frame="24000" sounding="true" tolerance="0"/>
//
// Where the playhead IS in one tab's view (proposal 09 §15). It reads the OPEN
// VIEW, not splayhead::derivedPos directly, so it gates the wiring — the walk,
// the resting position and the paint-time choice — rather than the arithmetic
// alone. The tab must already be open; the verb opens nothing, because an
// assertion that creates the thing it measures measures nothing.
//
// `sounding` is the state the cursor is drawn in: true = this root is being
// heard at the transport's current position, false = it is RESTING (drawn
// dimmed) and `frame` is where it rests.
class SAssertViewPlayheadAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "assert-view-playhead" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;
    QStringList knownAttributes() const override
    { return { QStringLiteral("root"), QStringLiteral("frame"),
               QStringLiteral("sounding"), QStringLiteral("tolerance"),
               QStringLiteral("inView") }; }
private:
    QString  root_;
    qint64   frame_ = 0;
    bool     frameGiven_ = false;
    QString  sounding_;
    QString  inView_;   // QBX-237: "true"/"false", checked only when given
    qint64   tolerance_ = 0;
};

// <assert-arrangement-visits root="Arr" from="0" to="384000"
//                            contains="..." absent="..." count="2"/>
//
// Proposal 58 R0: the PASSES a recording over master [from, to) would cut for
// arrangement `root` -- `splayhead::visits`, the function both recorders call,
// never a recomputation (the seam rule). Each visit is described as
//
//     [a,b)@pos u=<unitRate> l=<loops> r=<regionA>..<regionB>
//
// joined by "; ", plus a leading "n=<count> ". `contains`/`absent` are
// substrings of that string; `count` (checked when given) is the number of
// visits. The string is always logged, so a case can be measured with an
// assertion that cannot match. Reads the model only: it opens nothing.
class SAssertArrangementVisitsAction : public SAction {
public:
    QString name() const override { return QStringLiteral( "assert-arrangement-visits" ); }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;
    QStringList knownAttributes() const override
    { return { QStringLiteral("root"), QStringLiteral("from"),
               QStringLiteral("to"), QStringLiteral("contains"),
               QStringLiteral("absent"), QStringLiteral("count") }; }
private:
    QString root_;
    qint64  from_ = 0;
    qint64  to_   = 0;
    QString contains_;
    QString absent_;
    int     count_ = -1;
};

#endif  // STABTESTACTIONS_H
