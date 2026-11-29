#ifndef SMOVEPLUGINACTIONS_H
#define SMOVEPLUGINACTIONS_H

#include "app/actions/saction.h"

#include <QString>
#include <QStringList>

// QBX-225: MOVE an insert to another chain, or COPY it, in one undo step each.
// The verbs behind the FX strip's drag (a plain drag moves, a Ctrl/Cmd-drag
// copies) and scriptable like every other plugin verb.
//
//   <move-plugin trackPath="0" slotIndex="1" destTrack="2" destIndex="0"/>
//   <copy-plugin trackPath="0" slotIndex="1" destTrack="2" destIndex="-1"/>
//
// `destIndex` is the slot's FINAL index in the destination chain; -1 appends.
// An effect never lands in front of an instrument (clamped to 1, as
// insert-plugin clamps), and an instrument always lands in slot 0.
//
// MOVE RELINKS THE SAME SLOT OBJECT (SPluginChain::moveSlotBetween), never a
// remove + insert: what the slot owns travels with it -- the live instance and
// its state, its `param:` automation lanes, its sidechain key, its slot id, its
// model children (a NassauDigital program) and any editor window, whose
// registries are keyed by the slot. A RETURN TRACK fed by the slot follows it:
// it is re-pointed at the destination track in the same step (author,
// 2026-11-29). Within ONE chain move-plugin is reorder-plugin.
//
// COPY makes a NEW slot carrying the original's FULL state (author,
// 2026-11-28): the plugin state chunk (or a Missing slot's stored chunk,
// verbatim), the bypass flag, the sidechain key (same source, same tap) and a
// DEEP COPY of every model child (sobjectclone), so editing the copy's program
// leaves the original's alone. NOT copied: the `param:` automation lanes
// (author, 2026-11-29: state only), the slot id (a return keeps reading the
// original) and the editor-open flag.
//
// REFUSED, each with its own text, changing nothing:
//  - no slot at `slotIndex`, no lane or no plugin chain at either end;
//  - an INSTRUMENT onto a system lane, or onto a track that already has one;
//  - a KEYED insert where its key would be illegal: onto the key source itself
//    (a self edge), into a routing cycle, or into another arrangement;
//  - an insert that FEEDS A RETURN, moved where the return could not follow:
//    into another arrangement, onto the master, onto the return itself (a
//    self edge) or into a routing cycle;
//  - an insert whose model children (a sampler's asset links) already reach
//    the destination track (a sampler asset-link cycle, QBX-267);
//  - copy: a model child with no registered loader.
class SMovePluginAction : public SAction {
public:
    SMovePluginAction( const QString &trackPath = QString(), int slotIndex = 0,
                       const QString &destTrack = QString(), int destIndex = -1 );

    QString name() const override { return QStringLiteral( "move-plugin" ); }
    QStringList knownAttributes() const override
    {
        return { QStringLiteral( "trackPath" ), QStringLiteral( "slotIndex" ),
                 QStringLiteral( "destTrack" ), QStringLiteral( "destIndex" ) };
    }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString trackPath_;
    int     slotIndex_;
    QString destTrack_;
    int     destIndex_;
};

class SCopyPluginAction : public SAction {
public:
    SCopyPluginAction( const QString &trackPath = QString(), int slotIndex = 0,
                       const QString &destTrack = QString(), int destIndex = -1 );

    QString name() const override { return QStringLiteral( "copy-plugin" ); }
    QStringList knownAttributes() const override
    {
        return { QStringLiteral( "trackPath" ), QStringLiteral( "slotIndex" ),
                 QStringLiteral( "destTrack" ), QStringLiteral( "destIndex" ) };
    }
    SApplyResult apply( SProject *project ) override;
    void writeXml( QDomElement &elem ) const override;
    bool readXml( const QDomElement &elem, int version ) override;

private:
    QString trackPath_;
    int     slotIndex_;
    QString destTrack_;
    int     destIndex_;
};

#endif  // SMOVEPLUGINACTIONS_H
