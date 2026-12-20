# Smaragd application (proposal 14). The app is LAYERED (Phase 6):
#
#     app_model < app_core < app_objects < app_ui
#
# and since this file, the layers are COMPILE-TIME ENFORCED: each layer is
# an OBJECT library that publishes only its own modules' include dirs and
# links only the lower layers plus its declared engine modules — a
# cross-layer include (model -> actions, core -> objects, anything below the
# UI -> shell) fails to compile. Intra-layer module edges are still guarded
# by tools/check_layering.py.
#
# OBJECT (not STATIC) libraries are load-bearing: the actions and the
# loader/editor/extern-file registries self-register via static
# initializers, which STATIC libraries would silently drop at link time.
# Consequence: the executables must link ALL FOUR layer targets directly
# (object files do not propagate transitively through object libraries).

set(APP_MODEL_FILES
    # --- app/model
    model/include/app/model/sarrangements.h
    model/include/app/model/sappcontext.h
    model/include/app/model/sautomationlane.h
    model/include/app/model/sclipcolors.h
    model/include/app/model/sclipwindow.h
    model/include/app/model/sclipwindowgeometry.h
    model/include/app/model/sdefaultreset.h
    model/include/app/model/suifonts.h
    model/include/app/model/sfeelflowskeleton.h
    model/include/app/model/sdetaileditors.h
    model/include/app/model/sexternfile.h
    model/include/app/model/sexternfilelist.h
    model/include/app/model/sfilepathref.h
    model/include/app/model/svaultref.h
    model/include/app/model/slink.h
    model/include/app/model/sobject.h
    model/include/app/model/sobjectpath.h
    model/include/app/model/sobjectrenderer.h
    model/include/app/model/splacements.h
    model/include/app/model/sproject.h
    model/include/app/model/seditgroups.h
    model/include/app/model/sautofade.h
    model/include/app/model/srecordingfiles.h
    model/include/app/model/sunusedclips.h
    model/include/app/model/sunusedfiles.h
    model/include/app/model/sprojectprops.h
    model/include/app/model/srangeseed.h
    model/include/app/model/sarmcensus.h
    model/include/app/model/ssolorules.h
    model/include/app/model/sroutinggraph.h
    model/include/app/model/ssortedobjlist.h
    model/src/sappcontext.cpp
    model/src/sarrangements.cpp
    model/src/sautofade.cpp
    model/src/sautomationlane.cpp
    model/src/sclipcolors.cpp
    model/src/sclipwindow.cpp
    model/src/sclipwindowgeometry.cpp
    model/src/sdefaultreset.cpp
    model/src/sfeelflowskeleton.cpp
    model/src/sdetaileditors.cpp
    model/src/sexternfile.cpp
    model/src/sexternfilelist.cpp
    model/src/sfilepathref.cpp
    model/src/svaultref.cpp
    model/src/slink.cpp
    model/src/sobject.cpp
    model/src/sobjectrenderer.cpp
    model/src/splacements.cpp
    model/src/sproject.cpp
    model/src/srecordingfiles.cpp
    model/src/sunusedclips.cpp
    model/src/sunusedfiles.cpp
    model/src/sroutinggraph.cpp
)

set(APP_CORE_FILES
    # --- app/actions
    actions/include/app/actions/saction.h
    actions/include/app/actions/sactionhistory.h
    actions/include/app/actions/sactionqueue.h
    actions/include/app/actions/sactionregistry.h
    actions/include/app/actions/sactionundocommand.h
    actions/include/app/actions/scompositeaction.h
    actions/include/app/actions/scycleaction.h
    actions/include/app/actions/sgridaction.h
    actions/include/app/actions/smetronomeaction.h
    actions/include/app/actions/srenderaction.h
    actions/include/app/actions/ssetpropertyaction.h
    actions/include/app/actions/ssnaptogridaction.h
    actions/include/app/actions/stoggleplaybackaction.h
    actions/include/app/actions/stogglesettingaction.h
    actions/src/sactionhistory.cpp
    actions/src/sactionqueue.cpp
    actions/src/sactionregistry.cpp
    actions/src/sactionundocommand.cpp
    actions/src/scompositeaction.cpp
    actions/src/scycleaction.cpp
    actions/src/sgridaction.cpp
    actions/src/smetronomeaction.cpp
    actions/src/srenderaction.cpp
    actions/src/ssetprojectchannelsaction.cpp
    actions/src/ssetpropertyaction.cpp
    actions/src/ssnaptogridaction.cpp
    actions/src/stoggleplaybackaction.cpp
    # --- app/media (proposal 38 gate 1). No widget, ever: the source ABI,
    # the local provider and the id -> source registry. See
    # main/media/CONTRACT.md -- the compiler does NOT enforce the no-widget
    # rule (app_model links Qt::Widgets PUBLIC), a grep in media_source_test
    # does.
    media/include/app/media/sdelayedlocalsource.h
    media/include/app/media/smediaarchive.h
    media/include/app/media/slocalmediasource.h
    media/include/app/media/smediacache.h
    media/include/app/media/smediacredentials.h
    media/include/app/media/smediadrop.h
    media/include/app/media/smediaref.h
    media/include/app/media/smediaregistry.h
    media/include/app/media/smediasource.h
    media/include/app/media/smediatypes.h
    media/include/app/media/swebdavclient.h
    media/include/app/media/swebdavmediasource.h
    media/src/sdelayedlocalsource.cpp
    media/src/smediaarchive.cpp
    media/src/slocalmediasource.cpp
    media/src/smediacache.cpp
    media/src/smediadrop.cpp
    media/src/smedialocalwalker.h
    media/src/smedialocalwalker.cpp
    media/src/smediaref.cpp
    media/src/smediaregistry.cpp
    media/src/smediasource.cpp
    media/src/smediatypes.cpp
    # proposal 38 gate 4: the Nextcloud/WebDAV connector. UNIT-TEST ONLY --
    # no account, no UI, no qxa case reaches this yet (gate 5c). PROPFIND/GET
    # transport (swebdavclient) + the SMediaSource adapter (swebdavmediasource).
    media/src/swebdavclient.cpp
    media/src/swebdavmediasource.cpp
    # --- app/persistence
    persistence/include/app/persistence/sloadprojectaction.h
    persistence/include/app/persistence/sprojectloader.h
    persistence/include/app/persistence/sobjectclone.h
    persistence/include/app/persistence/ssaveprojectaction.h
    persistence/include/app/persistence/spurgeunusedclipsaction.h
    persistence/src/sloadprojectaction.cpp
    persistence/src/sprojectloader.cpp
    persistence/src/sobjectclone.cpp
    persistence/src/ssaveprojectaction.cpp
    persistence/src/spurgeunusedclipsaction.cpp
    # --- app/selection
    selection/include/app/selection/saddtoselectionaction.h
    selection/include/app/selection/sclearselectionaction.h
    selection/include/app/selection/sremovefromselectionaction.h
    selection/include/app/selection/sselectionmanager.h
    selection/include/app/selection/ssetselectionaction.h
    selection/include/app/selection/stoggleselectionaction.h
    selection/src/saddtoselectionaction.cpp
    selection/src/sclearselectionaction.cpp
    selection/src/sremovefromselectionaction.cpp
    selection/src/sselectionmanager.cpp
    selection/src/ssetselectionaction.cpp
    selection/src/stoggleselectionaction.cpp
)

set(APP_OBJECTS_FILES
    # --- app/objects/cut
    objects/cut/include/app/objects/cut/saddsampleaction.h
    objects/cut/include/app/objects/cut/scut.h
    objects/cut/include/app/objects/cut/scutrndrinline.h
    objects/cut/include/app/objects/cut/sduplicateclipaction.h
    objects/cut/include/app/objects/cut/sremoveclipaction.h
    objects/cut/include/app/objects/cut/sremovesampleaction.h
    objects/cut/include/app/objects/cut/srestorecontainerclipaction.h
    objects/cut/include/app/objects/cut/srestorepinnedclipaction.h
    objects/cut/include/app/objects/cut/sresizeclipaction.h
    objects/cut/include/app/objects/cut/saddtakeaction.h
    objects/cut/include/app/objects/cut/sremovetakeaction.h
    objects/cut/include/app/objects/cut/scleanuptakesaction.h
    objects/cut/include/app/objects/cut/srestoretakeaction.h
    objects/cut/include/app/objects/cut/scompmapactions.h
    objects/cut/include/app/objects/cut/ssetclipfadeaction.h
    objects/cut/include/app/objects/cut/smergecolumnsactions.h
    objects/cut/include/app/objects/cut/saudiopassverbs.h
    objects/cut/include/app/objects/cut/sselecttakeaction.h
    objects/cut/include/app/objects/cut/ssetclipeventchannelaction.h
    objects/cut/include/app/objects/cut/ssetclipnameaction.h
    objects/cut/include/app/objects/cut/ssetclippanaction.h
    objects/cut/include/app/objects/cut/ssetclipvolumeaction.h
    objects/cut/include/app/objects/cut/ssetpitchaction.h
    objects/cut/include/app/objects/cut/ssetformantpreserveaction.h
    objects/cut/include/app/objects/cut/ssetformantshiftaction.h
    objects/cut/include/app/objects/cut/splaceclipaction.h
    objects/cut/include/app/objects/cut/splacerecordingaction.h
    objects/cut/include/app/objects/cut/screatefileassetaction.h
    objects/cut/include/app/objects/cut/ssplitclipaction.h
    objects/cut/include/app/objects/cut/stakehelpers.h
    objects/cut/include/app/objects/cut/stakestack.h
    objects/cut/include/app/objects/cut/sunsplitclipaction.h
    objects/cut/include/app/objects/cut/swarpmarkeractions.h
    objects/cut/src/saddsampleaction.cpp
    objects/cut/src/saddtakeaction.cpp
    objects/cut/src/scut.cpp
    objects/cut/src/scutrndrinline.cpp
    objects/cut/src/sduplicateclipaction.cpp
    objects/cut/src/sremoveclipaction.cpp
    objects/cut/src/sremovesampleaction.cpp
    objects/cut/src/srestorecontainerclipaction.cpp
    objects/cut/src/srestorepinnedclipaction.cpp
    objects/cut/src/sremovetakeaction.cpp
    objects/cut/src/scleanuptakesaction.cpp
    objects/cut/src/srestoretakeaction.cpp
    objects/cut/src/sresizeclipaction.cpp
    objects/cut/src/scompmapactions.cpp
    objects/cut/src/ssetclipfadeaction.cpp
    objects/cut/src/smergecolumnsactions.cpp
    objects/cut/src/saudiopassverbs.cpp
    # --- app/objects/recplan (QBX-188): the record planner, at the RANK
    # of objects/cut and objects/midi so BOTH can use it.
    objects/recplan/include/app/objects/recplan/srecordplanner.h
    objects/recplan/src/srecordplanner.cpp
    objects/cut/src/sselecttakeaction.cpp
    objects/cut/src/ssetclipeventchannelaction.cpp
    objects/cut/src/ssetclipnameaction.cpp
    objects/cut/src/ssetclippanaction.cpp
    objects/cut/src/ssetclipvolumeaction.cpp
    objects/cut/src/ssetpitchaction.cpp
    objects/cut/src/ssetformantpreserveaction.cpp
    objects/cut/src/ssetformantshiftaction.cpp
    objects/cut/src/splaceclipaction.cpp
    objects/cut/src/splacerecordingaction.cpp
    objects/cut/src/screatefileassetaction.cpp
    objects/cut/src/ssplitclipaction.cpp
    objects/cut/src/stakehelpers.cpp
    objects/cut/src/stakestack.cpp
    objects/cut/src/sunsplitclipaction.cpp
    objects/cut/src/swarpmarkeractions.cpp
    # --- app/objects/wave
    objects/wave/include/app/objects/wave/splainwave.h
    objects/wave/include/app/objects/wave/splainwaverndrinline.h
    objects/wave/include/app/objects/wave/srecordingcontent.h
    objects/wave/include/app/objects/wave/srecordingrndrinline.h
    objects/wave/include/app/objects/wave/swaveformdraw.h
    objects/wave/src/splainwave.cpp
    objects/wave/src/splainwaverndrinline.cpp
    objects/wave/src/srecordingcontent.cpp
    objects/wave/src/srecordingrndrinline.cpp
    objects/wave/src/swaveformdraw.cpp
    # --- app/objects/midi
    objects/midi/include/app/objects/midi/smidiactionsupport.h
    objects/midi/include/app/objects/midi/smidiclipactions.h
    objects/midi/include/app/objects/midi/smidirecordactions.h
    objects/midi/include/app/objects/midi/smidicut.h
    objects/midi/include/app/objects/midi/smidieventactions.h
    objects/midi/include/app/objects/midi/smidifileactions.h
    objects/midi/include/app/objects/midi/smidirndrinline.h
    objects/midi/include/app/objects/midi/smidisequence.h
    objects/midi/src/smidiactionsupport.cpp
    objects/midi/src/smidiclipactions.cpp
    objects/midi/src/smidirecordactions.cpp
    objects/midi/src/seventpassverbs.cpp
    objects/midi/src/smidicut.cpp
    objects/midi/src/smidieventactions.cpp
    objects/midi/src/smidifileactions.cpp
    objects/midi/src/smidirndrinline.cpp
    objects/midi/src/smidisequence.cpp
    # objects/sampler (proposal 56 Q1): NassauDigital's model and verbs, at
    # the rank of objects/midi -- no edge to objects/track (Q-6).
    objects/sampler/include/app/objects/sampler/ssamplerprogram.h
    objects/sampler/include/app/objects/sampler/ssamplerslots.h
    objects/sampler/include/app/objects/sampler/ssampleractions.h
    objects/sampler/include/app/objects/sampler/ssamplerrecordactions.h
    objects/sampler/include/app/objects/sampler/ssamplerlibraryactions.h
    objects/sampler/include/app/objects/sampler/ssamplerexchange.h
    objects/sampler/include/app/objects/sampler/sdrumkitmap.h
    objects/sampler/include/app/objects/sampler/sdrumaudio.h
    objects/sampler/include/app/objects/sampler/smapdrumfolderaction.h
    objects/sampler/src/ssamplerprogram.cpp
    objects/sampler/src/ssamplerslots.cpp
    objects/sampler/src/ssampleractions.cpp
    objects/sampler/src/ssamplerrecordactions.cpp
    objects/sampler/src/ssamplerlibraryactions.cpp
    objects/sampler/src/ssamplerexchange.cpp
    objects/sampler/src/sdrumkitmap.cpp
    objects/sampler/src/sdrumaudio.cpp
    objects/sampler/src/smapdrumfolderaction.cpp
    # --- app/objects/track
    objects/track/include/app/objects/track/sinsertpluginaction.h
    objects/track/include/app/objects/track/sinstrumenttracks.h
    objects/track/include/app/objects/track/sautomationactions.h
    objects/track/include/app/objects/track/seteditgroupaction.h
    objects/track/include/app/objects/track/smoveclipaction.h
    objects/track/include/app/objects/track/spluginactionsupport.h
    objects/track/include/app/objects/track/sfeelflowbounce.h
    objects/track/include/app/objects/track/sfeelflowpose.h
    objects/track/include/app/objects/track/slearnfeelflowaction.h
    objects/track/include/app/objects/track/ssetfeelflowmodeaction.h
    objects/track/include/app/objects/track/spluginchain.h
    objects/track/include/app/objects/track/spluginslot.h
    objects/track/include/app/objects/track/sremovepluginaction.h
    objects/track/include/app/objects/track/sreorderpluginaction.h
    objects/track/include/app/objects/track/ssetpluginbypassaction.h
    objects/track/include/app/objects/track/ssetpluginparamaction.h
    objects/track/include/app/objects/track/sliveinputactions.h
    objects/track/include/app/objects/track/ssettrackmidiroutingaction.h
    objects/track/include/app/objects/track/ssettrackmuteaction.h
    objects/track/include/app/objects/track/srecordmode.h
    objects/track/include/app/objects/track/ssetlanehiddenaction.h
    objects/track/include/app/objects/track/ssettrackrecordmodeaction.h
    objects/track/include/app/objects/track/ssettracknameaction.h
    objects/track/include/app/objects/track/ssettracksoloaction.h
    objects/track/include/app/objects/track/ssettrackvolumeaction.h
    objects/track/include/app/objects/track/ssettrackpanaction.h
    objects/track/include/app/objects/track/strack.h
    objects/track/include/app/objects/track/strackcolormodifier.h
    objects/track/include/app/objects/track/strackpath.h
    objects/track/include/app/objects/track/strackrenderer.h
    objects/track/include/app/objects/track/strackrndrinline.h
    objects/track/src/sautomationactions.cpp
    objects/track/src/seteditgroupaction.cpp
    objects/track/src/sinsertpluginaction.cpp
    objects/track/src/sinstrumenttracks.cpp
    objects/track/src/smoveclipaction.cpp
    objects/track/src/sfeelflowbounce.cpp
    objects/track/src/sfeelflowpose.cpp
    objects/track/src/slearnfeelflowaction.cpp
    objects/track/src/ssetfeelflowmodeaction.cpp
    objects/track/src/spluginchain.cpp
    objects/track/src/spluginslot.cpp
    objects/track/src/sremovepluginaction.cpp
    objects/track/src/sreorderpluginaction.cpp
    objects/track/src/ssetpluginbypassaction.cpp
    objects/track/src/ssetpluginparamaction.cpp
    objects/track/include/app/objects/track/ssettrackmidioutputaction.h
    objects/track/src/sliveinputactions.cpp
    objects/track/src/ssettrackmidioutputaction.cpp
    objects/track/src/ssettrackmidiroutingaction.cpp
    objects/track/src/ssettrackmuteaction.cpp
    objects/track/src/srecordmode.cpp
    objects/track/src/ssetlanehiddenaction.cpp
    objects/track/src/ssettrackrecordmodeaction.cpp
    objects/track/src/ssettracknameaction.cpp
    objects/track/src/ssettracksoloaction.cpp
    objects/track/src/ssettrackvolumeaction.cpp
    objects/track/src/ssettrackpanaction.cpp
    objects/track/src/strack.cpp
    objects/track/src/strackcolormodifier.cpp
    objects/track/src/strackrndrinline.cpp
    # --- app/objects/fragment (proposal 41 M1). A path container with no
    # track identity — at the RANK of objects/track, not inside it (a
    # fragment must not inherit the track's plugin/instrument dependencies)
    # and not inside objects/cut (a fragment is content a cut WINDOWS; the
    # dependency runs cut -> fragment, never the reverse).
    objects/fragment/include/app/objects/fragment/slanefragment.h
    objects/fragment/src/slanefragment.cpp
    # --- app/objects/mixer
    objects/mixer/include/app/objects/mixer/saddtrackaction.h
    objects/mixer/include/app/objects/mixer/sdissolvearrangementaction.h
    objects/mixer/include/app/objects/mixer/sextractarrangementaction.h
    objects/mixer/include/app/objects/mixer/screatearrangementaction.h
    objects/mixer/include/app/objects/mixer/screateassetaction.h
    objects/mixer/include/app/objects/mixer/smovetrackaction.h
    objects/mixer/include/app/objects/mixer/splaceassetaction.h
    objects/mixer/include/app/objects/mixer/sremovearrangementaction.h
    objects/mixer/include/app/objects/mixer/sremoveassetaction.h
    objects/mixer/include/app/objects/mixer/srenameassetaction.h
    objects/mixer/include/app/objects/mixer/sremoveassetplacementaction.h
    objects/mixer/include/app/objects/mixer/sremovetrackaction.h
    objects/mixer/include/app/objects/mixer/sreparenttrackaction.h
    objects/mixer/include/app/objects/mixer/srestoretrackaction.h
    objects/mixer/include/app/objects/mixer/sstdmixer.h
    # --- proposal 48 M0: the ONE flattened lane walk and the ONE broadcast
    #     target rule, shared by the arranger's rows and (later) the mixer pane
    objects/mixer/include/app/objects/mixer/slaneorder.h
    objects/mixer/include/app/objects/mixer/strackbroadcast.h
    objects/mixer/src/slaneorder.cpp
    objects/mixer/src/strackbroadcast.cpp
    # --- pack-clips / unpack-clips / duplicate-asset-here (proposal 41 M2)
    objects/mixer/include/app/objects/mixer/spackclipsaction.h
    objects/mixer/include/app/objects/mixer/sunpackclipsaction.h
    objects/mixer/include/app/objects/mixer/sduplicateassethereaction.h
    # --- pack-selection: the multi-lane partition over pack-clips (the
    #     arranger's "Pack clips into fragment" menu item)
    objects/mixer/include/app/objects/mixer/spackselectionaction.h
    objects/mixer/src/saddtrackaction.cpp
    objects/mixer/src/sdissolvearrangementaction.cpp
    objects/mixer/src/sextractarrangementaction.cpp
    objects/mixer/src/screatearrangementaction.cpp
    objects/mixer/src/screateassetaction.cpp
    objects/mixer/src/smovetrackaction.cpp
    objects/mixer/src/splaceassetaction.cpp
    objects/mixer/src/sremovearrangementaction.cpp
    objects/mixer/src/sremoveassetaction.cpp
    objects/mixer/src/srenameassetaction.cpp
    objects/mixer/src/sremoveassetplacementaction.cpp
    objects/mixer/src/sremovetrackaction.cpp
    objects/mixer/include/app/objects/mixer/ssendlaneactions.h
    objects/mixer/include/app/objects/mixer/ssendtapactions.h
    objects/mixer/include/app/objects/mixer/sreturntrackactions.h
    objects/mixer/include/app/objects/mixer/ssidechainactions.h
    objects/mixer/include/app/objects/mixer/smovepluginactions.h
    objects/mixer/src/ssendlaneactions.cpp
    objects/mixer/src/ssendtapactions.cpp
    objects/mixer/src/sreturntrackactions.cpp
    objects/mixer/src/ssidechainactions.cpp
    objects/mixer/src/smovepluginactions.cpp
    objects/mixer/src/sreparenttrackaction.cpp
    objects/mixer/src/srestoretrackaction.cpp
    objects/mixer/src/sstdmixer.cpp
    objects/mixer/src/spackclipsaction.cpp
    objects/mixer/src/sunpackclipsaction.cpp
    objects/mixer/src/sduplicateassethereaction.cpp
    objects/mixer/src/spackselectionaction.cpp
)

set(APP_UI_FILES
    # --- app/theme. The widget STYLE and its colour tokens: SBrownProStyle
    # (a QProxyStyle over Fusion) plus the STheme installer. A LEAF -- it
    # includes no other app/<module> header, which is what keeps it out of the
    # app's one big dependency cycle; the shell reads the persisted preference
    # and hands the resolved name in.
    theme/include/app/theme/sbrownprostyle.h
    theme/include/app/theme/sthemecolors.h
    theme/include/app/theme/stheme.h
    theme/src/sbrownprostyle.cpp
    theme/src/sthemecolors.cpp
    theme/src/stheme.cpp
    # --- app/timeline
    timeline/include/app/timeline/sclippropertiespanel.h
    timeline/include/app/timeline/sgridtoolbar.h
    timeline/include/app/timeline/sobjecttreeview.h
    timeline/include/app/timeline/ssmvmixercontrol.h
    timeline/include/app/timeline/ssubmit.h
    timeline/include/app/timeline/strackgestures.h
    timeline/include/app/timeline/sstdmixerview.h
    timeline/include/app/timeline/strackdetailpanel.h
    timeline/include/app/timeline/scollapsiblesection.h
    timeline/include/app/timeline/ssendstrip.h
    timeline/include/app/timeline/sfeelflowpanel.h
    timeline/include/app/timeline/sfeelflowpuppet.h
    timeline/include/app/timeline/sfadercurve.h
    timeline/include/app/timeline/spanscale.h
    timeline/include/app/timeline/sstatebutton.h
    timeline/include/app/timeline/smonitorspeaker.h
    timeline/include/app/timeline/sfollowplayhead.h
    timeline/include/app/timeline/slevelmeter.h
    timeline/include/app/timeline/strackheaderresizer.h
    timeline/include/app/timeline/szoomscrollbar.h
    timeline/src/sautomationlane.h
    timeline/src/sautomationlane.cpp
    timeline/src/ssendstrip.cpp
    timeline/src/sfeelflowpanel.cpp
    timeline/src/sfeelflowpuppet.cpp
    timeline/src/sclippropertiespanel.cpp
    timeline/src/sgridtoolbar.cpp
    timeline/src/sobjecttreeview.cpp
    timeline/src/ssmvmixercontrol.cpp
    timeline/src/smonitorspeaker.cpp
    timeline/src/sstatebutton.cpp
    timeline/src/ssubmit.cpp
    timeline/src/strackgestures.cpp
    timeline/src/sstdmixerview.cpp
    timeline/src/strackdetailpanel.cpp
    timeline/src/scollapsiblesection.cpp
    timeline/src/slevelmeter.cpp
    timeline/src/strackheaderresizer.cpp
    timeline/src/szoomscrollbar.cpp
    # --- app/eventui (proposal 37 P4)
    eventui/include/app/eventui/seventeditordock.h
    eventui/include/app/eventui/seventeditorview.h
    eventui/include/app/eventui/seventtimeaxis.h
    eventui/include/app/eventui/seventtimeruler.h
    eventui/include/app/eventui/spianorollview.h
    eventui/include/app/eventui/svirtualkeyboarddock.h
    eventui/src/seventeditordock.cpp
    eventui/src/seventeditorview.cpp
    eventui/src/seventtimeaxis.cpp
    eventui/src/seventtimeruler.cpp
    eventui/src/spianorollview.cpp
    eventui/src/svirtualkeyboarddock.cpp
    # --- app/mediabrowser (proposal 38 gate 2). The media browser DOCK, and
    # nothing else: the source ABI, the providers and (later) the cache live in
    # app/media, one layer down, where no widget may appear. Rank of
    # pluginui/eventui -- a UI slice that is hosted by the shell.
    mediabrowser/include/app/mediabrowser/smediabrowserpanel.h
    mediabrowser/src/smediabrowserpanel.cpp
    # --- app/mixerui (proposal 48 M1). The mixer PANE and nothing else, on the
    # mediabrowser's precedent one rank over: a UI slice the shell hosts. It
    # MOUNTS widgets the arranger already owns (SLevelMeter, SPluginEffectStrip,
    # SSendStrip) rather than re-implementing them -- "a second MOUNT of rules
    # the arranger already owns, never a second COPY of them".
    mixerui/include/app/mixerui/smixerpane.h
    mixerui/include/app/mixerui/smixerstrip.h
    mixerui/src/smixerpane.cpp
    mixerui/src/smixerstrip.cpp
    # --- app/pluginui
    pluginui/include/app/pluginui/spluginappeditors.h
    pluginui/include/app/pluginui/spluginbrowserdialog.h
    pluginui/include/app/pluginui/spluginedittoggle.h
    pluginui/include/app/pluginui/splugineffectstrip.h
    pluginui/include/app/pluginui/spluginnativeeditor.h
    pluginui/include/app/pluginui/spluginparamereditor.h
    pluginui/src/spluginappeditors.cpp
    pluginui/src/spluginbrowserdialog.cpp
    pluginui/src/spluginedittoggle.cpp
    pluginui/src/splugineffectstrip.cpp
    pluginui/src/spluginnativeeditor.cpp
    pluginui/src/spluginparamereditor.cpp
    # --- app/samplerui (proposal 56 Q7, QBX-279). NassauDigital's editor
    # WINDOW, at the rank of pluginui/eventui: it registers into pluginui's
    # app-editor registry from a static initializer (legal in an OBJECT
    # library), so the FX strip opens it without naming it.
    samplerui/include/app/samplerui/ssamplereditor.h
    samplerui/include/app/samplerui/ssampleredges.h
    samplerui/include/app/samplerui/ssamplerviews.h
    samplerui/include/app/samplerui/ssamplerxmlpane.h
    samplerui/include/app/samplerui/ssamplerzones.h
    samplerui/src/ssamplereditor.cpp
    samplerui/src/ssampleredges.cpp
    samplerui/src/ssamplerviews.cpp
    samplerui/src/ssamplerxmlpane.cpp
    samplerui/src/ssamplerzones.cpp
    # --- app/servicesui
    servicesui/include/app/servicesui/scleanuptakesdialog.h
    servicesui/include/app/servicesui/spurgeunusedclipsdialog.h
    servicesui/include/app/servicesui/slogmodel.h
    servicesui/include/app/servicesui/slogview.h
    servicesui/include/app/servicesui/soptions.h
    servicesui/include/app/servicesui/soptionsdialog.h
    servicesui/include/app/servicesui/sprojectsettingsdialog.h
    servicesui/include/app/servicesui/srecordingprogress.h
    servicesui/include/app/servicesui/srenderdialog.h
    servicesui/include/app/servicesui/srenderprogress.h
    servicesui/include/app/servicesui/stransportoptionactions.h
    servicesui/include/app/servicesui/svaultdialog.h
    servicesui/include/app/servicesui/svaulttrashdialog.h
    servicesui/include/app/servicesui/smissingsamplesdialog.h
    servicesui/src/scleanuptakesdialog.cpp
    servicesui/src/spurgeunusedclipsdialog.cpp
    servicesui/src/slogmodel.cpp
    servicesui/src/slogview.cpp
    servicesui/src/soptions.cpp
    servicesui/src/soptionsdialog.cpp
    servicesui/src/sprojectsettingsdialog.cpp
    servicesui/src/srecordingprogress.cpp
    servicesui/src/srenderdialog.cpp
    servicesui/src/srenderprogress.cpp
    servicesui/src/stransportoptionactions.cpp
    servicesui/src/svaultdialog.cpp
    servicesui/src/svaulttrashdialog.cpp
    servicesui/src/smissingsamplesdialog.cpp
    # --- app/shell
    shell/include/app/shell/sapplication.h
    shell/include/app/shell/sautomationrecorder.h
    shell/include/app/shell/saudiorecorder.h
    shell/include/app/shell/sunusedrecordingsview.h
    shell/include/app/shell/stransportreadout.h
    shell/include/app/shell/srecordplacement.h
    shell/include/app/shell/sliveinputsource.h
    shell/include/app/shell/slivemonitor.h
    shell/include/app/shell/sliveplanbuilder.h
    shell/include/app/shell/smediaaccountmanager.h
    shell/include/app/shell/smidiinputhub.h
    shell/include/app/shell/smidioutpump.h
    shell/include/app/shell/smidirecorder.h
    shell/include/app/shell/ssamplerkeytaps.h
    shell/include/app/shell/skeyaudition.h
    shell/include/app/shell/smidiinputheldkeys.h
    shell/include/app/shell/splayheadclock.h
    shell/include/app/shell/sviewtabs.h
    shell/include/app/shell/slanebadge.h
    shell/include/app/shell/ssoloindicator.h
    shell/include/app/shell/sarmindicator.h
    shell/include/app/shell/smainwindow.h
    shell/include/app/shell/ssecretstore.h
    shell/include/app/shell/srecordmodeseed.h
    shell/include/app/shell/sautofadeseed.h
    shell/include/app/shell/ssettings.h
    shell/include/app/shell/svault.h
    shell/include/app/shell/svaultindex.h
    shell/include/app/shell/sprefgroups.h
    shell/include/app/shell/sroamingprefs.h
    shell/include/app/shell/svaultrefactions.h
    shell/include/app/shell/svaulttrash.h
    shell/include/app/shell/sselfcontained.h
    shell/include/app/shell/svaultentry.h
    shell/include/app/shell/svaultentryui.h
    shell/include/app/shell/svaultentrybrowsermenu.h
    shell/include/app/shell/sarchivedrop.h
    shell/include/app/shell/smissingsamples.h
    shell/include/app/shell/svaultbrowsermenu.h
    shell/include/app/shell/svaultmediasource.h
    shell/include/app/shell/sdrumkitui.h
    shell/include/app/shell/sdrumkitreportdialog.h
    shell/src/sautomationrecorder.cpp
    shell/src/sdrumkitui.cpp
    shell/src/sdrumkitreportdialog.cpp
    shell/src/sapplication.cpp
    shell/include/app/shell/sgesturewatch.h
    shell/src/sgesturewatch.cpp
    shell/include/app/shell/ssamplerwiring.h
    shell/src/ssamplerwiring.cpp
    shell/src/saudiorecorder.cpp
    shell/src/sunusedrecordingsview.cpp
    shell/src/stransportreadout.cpp
    shell/src/sliveinputsource.cpp
    shell/src/slivemonitor.cpp
    shell/src/sliveplanbuilder.cpp
    shell/src/smediaaccountmanager.cpp
    shell/src/smidiinputhub.cpp
    shell/src/smidioutpump.cpp
    shell/src/smidirecorder.cpp
    shell/src/ssamplerkeytaps.cpp
    shell/src/skeyaudition.cpp
    shell/src/smidiinputheldkeys.cpp
    shell/src/sviewtabs.cpp
    shell/src/slanebadge.cpp
    shell/src/ssoloindicator.cpp
    shell/src/sarmindicator.cpp
    shell/src/smainwindow.cpp
    shell/src/ssecretstore.cpp
    shell/src/ssecretstorebackend.h
    shell/src/srecordmodeseed.cpp
    shell/src/sautofadeseed.cpp
    shell/src/ssettings.cpp
    shell/src/svault.cpp
    shell/src/svaultindex.cpp
    shell/src/sprefgroups.cpp
    shell/src/sroamingprefs.cpp
    shell/src/svaultrefactions.cpp
    shell/src/svaulttrash.cpp
    shell/src/sselfcontained.cpp
    shell/src/svaultentry.cpp
    shell/src/svaultentryui.cpp
    shell/src/svaultentrybrowsermenu.cpp
    shell/src/sarchivedrop.cpp
    shell/src/smissingsamples.cpp
    shell/src/svaultbrowsermenu.cpp
    shell/src/svaultmediasource.cpp
    # --- app/testkit
    testkit/include/app/testkit/sactionrunner.h
    testkit/include/app/testkit/sactionscript.h
    testkit/include/app/testkit/sassertaudioenergyaction.h
    testkit/include/app/testkit/sassertautomationvalueaction.h
    testkit/include/app/testkit/sautomationuitestactions.h
    testkit/include/app/testkit/sassertaudiofrequencyaction.h
    testkit/include/app/testkit/sassertaudioperiodaction.h
    testkit/include/app/testkit/sassertaudiolengthaction.h
    testkit/include/app/testkit/sassertaudiopeakaction.h
    testkit/include/app/testkit/sassertchannelsdifferaction.h
    testkit/include/app/testkit/sassertclipchannelsaction.h
    testkit/include/app/testkit/sdemandedpage.h
    testkit/include/app/testkit/sassertpropertyaction.h
    testkit/include/app/testkit/sprojectsettingsactions.h
    testkit/include/app/testkit/soutputdevicetestactions.h
    testkit/include/app/testkit/smainactiontestactions.h
    testkit/include/app/testkit/sasserttrackchannelsaction.h
    testkit/include/app/testkit/sassertfilecontainsaction.h
    testkit/include/app/testkit/sassertclipwindowaction.h
    testkit/include/app/testkit/sasserthovermodeaction.h
    testkit/include/app/testkit/sdetailpanetestactions.h
    testkit/include/app/testkit/suifonttestactions.h
    testkit/include/app/testkit/smixertestactions.h
    testkit/include/app/testkit/saudiooptionstestactions.h
    testkit/include/app/testkit/sassertrecordmodeaction.h
    testkit/include/app/testkit/sasserttakecolumnaction.h
    testkit/include/app/testkit/sassertclipmixaction.h
    testkit/include/app/testkit/sassertenvelopeaction.h
    testkit/include/app/testkit/sassertfileidenticalaction.h
    testkit/include/app/testkit/sassertlogaction.h
    testkit/include/app/testkit/sapplycompositeaction.h
    testkit/include/app/testkit/slivetestactions.h
    testkit/include/app/testkit/srecordtestactions.h
    testkit/include/app/testkit/smidirecordtestactions.h
    testkit/include/app/testkit/sassertsourcepositionaction.h
    testkit/include/app/testkit/sdragclipedgeaction.h
    testkit/include/app/testkit/seventuitestactions.h
    testkit/include/app/testkit/sdumpplaybackcaptureaction.h
    testkit/include/app/testkit/sgrouptrackaction.h
    testkit/include/app/testkit/slanelayouttestactions.h
    testkit/include/app/testkit/slogstressaction.h
    testkit/include/app/testkit/smediatestactions.h
    testkit/include/app/testkit/smetertestactions.h
    testkit/include/app/testkit/smiditestactions.h
    testkit/include/app/testkit/spluginuitestactions.h
    testkit/include/app/testkit/ssamplertestactions.h
    testkit/include/app/testkit/sqtfreetestactions.h
    testkit/include/app/testkit/ssampleruitestactions.h
    testkit/include/app/testkit/sdrumkituitestactions.h
    testkit/include/app/testkit/sreportpagememoryaction.h
    testkit/include/app/testkit/sscreenshotaction.h
    testkit/include/app/testkit/sclicklaneaction.h
    testkit/include/app/testkit/spurgeunusedclipstestactions.h
    testkit/include/app/testkit/sfollowtestactions.h
    testkit/include/app/testkit/sassertsignalreceiversaction.h
    testkit/include/app/testkit/ssidecartestactions.h
    testkit/include/app/testkit/sfragmentdeleteclipaction.h
    testkit/include/app/testkit/sslipclipaction.h
    testkit/include/app/testkit/stestfilepath.h
    testkit/include/app/testkit/sarrangementtabactions.h
    testkit/include/app/testkit/stabtestactions.h
    testkit/include/app/testkit/strackselectionactions.h
    testkit/include/app/testkit/stransporttestactions.h
    testkit/include/app/testkit/srenderdialogtestactions.h
    testkit/include/app/testkit/sstatusbartestactions.h
    testkit/include/app/testkit/sassertunsavedchangesaction.h
    testkit/include/app/testkit/ssavewindowlayoutaction.h
    testkit/include/app/testkit/srestorewindowlayoutaction.h
    testkit/include/app/testkit/sassertmasterinputsaction.h
    testkit/include/app/testkit/scloseprojectaction.h
    testkit/include/app/testkit/sopenprojectaction.h
    testkit/include/app/testkit/sdrainpendingdeletesaction.h
    testkit/include/app/testkit/sassertsystemlaneaction.h
    testkit/include/app/testkit/sassertsendsaction.h
    testkit/include/app/testkit/sassertsendinputsaction.h
    testkit/include/app/testkit/sassertreturntrackaction.h
    testkit/include/app/testkit/scapturetestactions.h
    testkit/include/app/testkit/sreapplyprobeactions.h
    testkit/include/app/testkit/slifetimeprobeactions.h
    testkit/include/app/testkit/sassertpluginsidechainaction.h
    testkit/include/app/testkit/sassertpathlatencyaction.h
    testkit/include/app/testkit/spluginlatencytestactions.h
    testkit/include/app/testkit/ssendstripactions.h
    testkit/include/app/testkit/svaulttestactions.h
    testkit/include/app/testkit/svaultindextestactions.h
    testkit/include/app/testkit/sroamingprefstestactions.h
    testkit/include/app/testkit/svaultreftestactions.h
    testkit/include/app/testkit/svaultentrytestactions.h
    testkit/include/app/testkit/svaulttrashtestactions.h
    testkit/src/sactionrunner.cpp
    testkit/src/sactionscript.cpp
    testkit/src/sassertaudioenergyaction.cpp
    testkit/src/sassertautomationvalueaction.cpp
    testkit/src/sautomationuitestactions.cpp
    testkit/src/sassertaudiofrequencyaction.cpp
    testkit/src/sassertaudioperiodaction.cpp
    testkit/src/sassertaudiolengthaction.cpp
    testkit/src/sassertaudiopeakaction.cpp
    testkit/src/sassertchannelsdifferaction.cpp
    testkit/src/sassertclipchannelsaction.cpp
    testkit/src/sdemandedpage.cpp
    testkit/src/sassertpropertyaction.cpp
    testkit/src/sprojectsettingsactions.cpp
    testkit/src/soutputdevicetestactions.cpp
    testkit/src/smainactiontestactions.cpp
    testkit/src/sasserttrackchannelsaction.cpp
    testkit/src/sassertfilecontainsaction.cpp
    testkit/src/sassertclipwindowaction.cpp
    testkit/src/sasserthovermodeaction.cpp
    testkit/src/sdetailpanetestactions.cpp
    testkit/src/suifonttestactions.cpp
    testkit/src/smixertestactions.cpp
    testkit/src/saudiooptionstestactions.cpp
    testkit/src/sassertrecordmodeaction.cpp
    testkit/src/sasserttakecolumnaction.cpp
    testkit/src/sassertclipmixaction.cpp
    testkit/src/sassertenvelopeaction.cpp
    testkit/src/sassertfileidenticalaction.cpp
    testkit/src/sassertlogaction.cpp
    testkit/src/sapplycompositeaction.cpp
    testkit/src/slivetestactions.cpp
    testkit/src/srecordtestactions.cpp
    testkit/src/smidirecordtestactions.cpp
    testkit/src/sassertsourcepositionaction.cpp
    testkit/src/sclicklaneaction.cpp
    testkit/src/spurgeunusedclipstestactions.cpp
    testkit/src/sfollowtestactions.cpp
    testkit/src/sassertsignalreceiversaction.cpp
    testkit/src/sdragclipedgeaction.cpp
    testkit/src/seventuitestactions.cpp
    testkit/src/sdumpplaybackcaptureaction.cpp
    testkit/src/sgrouptrackaction.cpp
    testkit/src/slanelayouttestactions.cpp
    testkit/src/slogstressaction.cpp
    testkit/src/smediatestactions.cpp
    testkit/src/sexternmediatestactions.cpp
    testkit/src/smetertestactions.cpp
    testkit/include/app/testkit/smidiouttestactions.h
    testkit/src/smidiouttestactions.cpp
    testkit/src/smidiintestactions.cpp
    testkit/src/smiditestactions.cpp
    testkit/src/spluginuitestactions.cpp
    testkit/src/ssamplertestactions.cpp
    testkit/src/sqtfreetestactions.cpp
    testkit/src/ssampleruitestactions.cpp
    testkit/src/sdrumkituitestactions.cpp
    testkit/src/sreportpagememoryaction.cpp
    testkit/src/sscreenshotaction.cpp
    testkit/src/ssidecartestactions.cpp
    testkit/src/sfragmentdeleteclipaction.cpp
    testkit/src/sslipclipaction.cpp
    testkit/src/stestfilepath.cpp
    testkit/src/sarrangementtabactions.cpp
    testkit/src/stabtestactions.cpp
    testkit/src/svaulttestactions.cpp
    testkit/src/svaultindextestactions.cpp
    testkit/src/sroamingprefstestactions.cpp
    testkit/src/svaultreftestactions.cpp
    testkit/src/svaultentrytestactions.cpp
    testkit/src/svaulttrashtestactions.cpp
    testkit/src/sarrangementtestactions.cpp
    testkit/src/strackselectionactions.cpp
    testkit/src/stransporttestactions.cpp
    testkit/src/srenderdialogtestactions.cpp
    testkit/src/sstatusbartestactions.cpp
    testkit/src/sassertunsavedchangesaction.cpp
    testkit/src/ssavewindowlayoutaction.cpp
    testkit/src/srestorewindowlayoutaction.cpp
    testkit/src/sassertmasterinputsaction.cpp
    testkit/src/scloseprojectaction.cpp
    testkit/src/sopenprojectaction.cpp
    testkit/src/sdrainpendingdeletesaction.cpp
    testkit/src/sassertsystemlaneaction.cpp
    testkit/src/sassertsendsaction.cpp
    testkit/src/sassertsendinputsaction.cpp
    testkit/src/sassertreturntrackaction.cpp
    testkit/src/scapturetestactions.cpp
    testkit/src/sreapplyprobeactions.cpp
    testkit/src/slifetimeprobeactions.cpp
    testkit/src/sassertpluginsidechainaction.cpp
    testkit/src/sassertpathlatencyaction.cpp
    testkit/src/spluginlatencytestactions.cpp
    testkit/src/ssendstripactions.cpp
    # proposal 38 gate 4: the WebDAV stub server. Deliberately NOT under
    # include/app/testkit/ -- it is not part of testkit's public action-verb
    # API, only a fixture two things link directly: this gate's own
    # webdav_source_test (main/media/tests/, via an explicit extra include
    # dir -- see the webdav_source_test target below) and gate 5c's
    # `media-webdav-stub` verb, which will live in smaragd.exe.
    testkit/src/swebdavstub.h
    testkit/src/swebdavstub.cpp
)

# Layer 1 — the document model (+ the Phase 6 seams: SAppContext,
# sdetaileditors, sobjectpath). Engine access: exactly APP_ENG(model).
add_library(app_model OBJECT ${APP_MODEL_FILES})
target_include_directories(app_model PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/model/include)
target_link_libraries(app_model
    PUBLIC
        tw_core tw_graph tw_pages tw_schedule tw_sources tw_events
        Qt${QT_VERSION_MAJOR}::Core
        Qt${QT_VERSION_MAJOR}::Gui
        Qt${QT_VERSION_MAJOR}::Widgets
        Qt${QT_VERSION_MAJOR}::Xml
)

# Layer 2 — command framework, persistence, selection.
add_library(app_core OBJECT ${APP_CORE_FILES})
target_include_directories(app_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/actions/include
    ${CMAKE_CURRENT_SOURCE_DIR}/media/include
    ${CMAKE_CURRENT_SOURCE_DIR}/persistence/include
    ${CMAKE_CURRENT_SOURCE_DIR}/selection/include
)
# THE ONE DECOMPRESSOR's engine (plan 59 V4, QBX-361): miniz (MIT), vendored
# in third_party/miniz with its LICENSE, built as plain C. Only
# media/src/smediaarchive.cpp uses it in the product (behind its own small
# API); the testkit's generated-zip writer (stestzip.h) uses its Deflate and
# CRC for the fixtures. The zlib-compatible names are switched off so it can
# never collide with a zlib something else links.
add_library(qbx_miniz STATIC ${CMAKE_SOURCE_DIR}/third_party/miniz/miniz.c)
target_include_directories(qbx_miniz PUBLIC ${CMAKE_SOURCE_DIR}/third_party/miniz)
target_compile_definitions(qbx_miniz PUBLIC MINIZ_NO_ZLIB_COMPATIBLE_NAMES)
set_target_properties(qbx_miniz PROPERTIES POSITION_INDEPENDENT_CODE ON AUTOMOC OFF)
# Third-party code: its warnings are not ours to fix.
if(NOT MSVC)
    target_compile_options(qbx_miniz PRIVATE -w)
endif()
target_link_libraries(app_core PUBLIC qbx_miniz)

# Qt::Network and Qt::Concurrent arrive with app/media (proposal 38). Neither
# is used by gate 1 -- Network is gate 4's WebDAV client -- but they are linked
# on the layer rather than the module because LAYERS, not modules, are the
# CMake targets (§B.1). They propagate upward; that is the one accepted
# impurity.
target_link_libraries(app_core PUBLIC
    app_model tw_render
    Qt${QT_VERSION_MAJOR}::Network
    Qt${QT_VERSION_MAJOR}::Concurrent
)

# Layer 3 — the object slices (cut, wave, track, mixer).
add_library(app_objects OBJECT ${APP_OBJECTS_FILES})
target_include_directories(app_objects PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/objects/cut/include
    ${CMAKE_CURRENT_SOURCE_DIR}/objects/recplan/include
    ${CMAKE_CURRENT_SOURCE_DIR}/objects/midi/include
    ${CMAKE_CURRENT_SOURCE_DIR}/objects/sampler/include
    ${CMAKE_CURRENT_SOURCE_DIR}/objects/wave/include
    ${CMAKE_CURRENT_SOURCE_DIR}/objects/track/include
    ${CMAKE_CURRENT_SOURCE_DIR}/objects/fragment/include
    ${CMAKE_CURRENT_SOURCE_DIR}/objects/mixer/include
)
target_link_libraries(app_objects PUBLIC app_core tw_mix tw_plugins tw_sidecar tw_sampler)

# Layer 4 — the UI and the shell (the only layer that may see everything).
add_library(app_ui OBJECT ${APP_UI_FILES})
target_include_directories(app_ui PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/theme/include
    ${CMAKE_CURRENT_SOURCE_DIR}/timeline/include
    ${CMAKE_CURRENT_SOURCE_DIR}/eventui/include
    ${CMAKE_CURRENT_SOURCE_DIR}/mediabrowser/include
    ${CMAKE_CURRENT_SOURCE_DIR}/mixerui/include
    ${CMAKE_CURRENT_SOURCE_DIR}/pluginui/include
    ${CMAKE_CURRENT_SOURCE_DIR}/samplerui/include
    ${CMAKE_CURRENT_SOURCE_DIR}/servicesui/include
    ${CMAKE_CURRENT_SOURCE_DIR}/shell/include
    ${CMAKE_CURRENT_SOURCE_DIR}/testkit/include
)
# XPM icon includes ("pix/zoomin.xpm") resolve from the smaragd/ source root.
target_include_directories(app_ui PRIVATE ${CMAKE_SOURCE_DIR})
target_link_libraries(app_ui PUBLIC app_objects tw303a)

# --- SSecretStore backends (proposal 38 GATE 5a, main/shell/CONTRACT.md) -----
# `dpapi` and `keychain` follow the platform unconditionally -- crypt32 ships
# with MinGW and Security.framework ships in the macOS SDK, so neither is a
# new dependency (mirrors ENABLE_WASAPI/ENABLE_COREAUDIO's "always available on
# their platform" shape in the top-level CMakeLists.txt). `libsecret` is
# genuinely optional: TW_HAVE_LIBSECRET defaults to whatever pkg-config found
# at configure time, exactly the TW_HAVE_CLAP/TW_HAVE_VST3 discipline in
# tw303a/CMakeLists.txt -- when it is OFF, ssecretstore_linux.cpp is not even
# added to the build, and resolveBackend()'s Linux default falls through to
# "none".
if(SMARAGD_WINDOWS)
    target_sources(app_ui PRIVATE
        shell/src/ssecretstore_win.cpp
    )
    target_compile_definitions(app_ui PRIVATE TW_HAVE_DPAPI=1)
    target_link_libraries(app_ui PRIVATE crypt32)
    message(STATUS "app_ui: SSecretStore DPAPI backend enabled")

    # Propagated to the top-level CMakeLists.txt (PARENT_SCOPE, unset/false
    # everywhere this if() does not run) so the qxa cases that need a REAL
    # on-disk backend can gate on "was TW_HAVE_DPAPI actually compiled" rather
    # than restating `if(WIN32)` as a second, independent authority that could
    # drift from this one.
    set(SMARAGD_HAVE_DPAPI TRUE PARENT_SCOPE)
endif()

if(SMARAGD_MACOS)
    find_library(SMARAGD_SECURITY_FRAMEWORK Security)
    target_sources(app_ui PRIVATE
        shell/src/ssecretstore_mac.mm
    )
    target_compile_definitions(app_ui PRIVATE TW_HAVE_KEYCHAIN=1)
    target_link_libraries(app_ui PRIVATE ${SMARAGD_SECURITY_FRAMEWORK})
    message(STATUS "app_ui: SSecretStore Keychain backend enabled (no CI runs on macOS; see docs/MACOS_GATE.md)")
endif()

set(_smaragd_have_libsecret FALSE)
if(SMARAGD_LINUX)
    find_package(PkgConfig)
    if(PkgConfig_FOUND)
        pkg_check_modules(LIBSECRET IMPORTED_TARGET libsecret-1)
        if(LIBSECRET_FOUND)
            set(_smaragd_have_libsecret TRUE)
        endif()
    endif()
endif()
option(TW_HAVE_LIBSECRET
    "Build the libsecret credential backend for SSecretStore (Linux)"
    ${_smaragd_have_libsecret})
if(SMARAGD_LINUX AND TW_HAVE_LIBSECRET)
    target_sources(app_ui PRIVATE
        shell/src/ssecretstore_linux.cpp
    )
    target_compile_definitions(app_ui PRIVATE TW_HAVE_LIBSECRET=1)
    target_link_libraries(app_ui PRIVATE PkgConfig::LIBSECRET)
    message(STATUS "app_ui: SSecretStore libsecret backend enabled (secret_store_test is excluded from CI; see docs/LINUX_GATE.md)")
elseif(SMARAGD_LINUX)
    message(STATUS "app_ui: libsecret not found; SSecretStore falls back to the 'none' backend on Linux "
                    "(install libsecret-1-dev and re-configure to enable it)")
endif()

# Optionally embed a bundled UI font. Drop a TTF at main/resources/FreeSans.ttf
# and re-run CMake: it is compiled into the binary (AUTORCC) and used as the
# default, antialiased UI font (see main.cpp). If absent, the platform default
# font is used and the build is unaffected. (GNU FreeFont / FreeSans is GPL with
# a font exception, so bundling it in the application is fine.)
set(SMARAGD_MAIN_SOURCES shell/src/main.cpp)
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/resources/FreeSans.ttf)
    list(APPEND SMARAGD_MAIN_SOURCES resources/fonts.qrc)
    message(STATUS "Smaragd: embedding bundled font resources/FreeSans.ttf")
else()
    message(STATUS "Smaragd: resources/FreeSans.ttf not found; using the platform default font")
endif()

# SMARAGD_WIN_CONSOLE: when ON (the default), the Windows build uses the
# CONSOLE subsystem so stderr/stdout — including the twsyslog.h shim's
# vfprintf calls and Qt's qDebug() — appear in the launching console.
# Flip to OFF for a release build that should not pop a console window.
option(SMARAGD_WIN_CONSOLE
    "Build the Windows binary against the CONSOLE subsystem (shows stderr)" ON)

# SMARAGD_LOG_CONSOLE_DEFAULT (proposal 24): whether TwLog tees to stderr when
# the user has expressed no preference. ORTHOGONAL to SMARAGD_WIN_CONSOLE, which
# only decides whether Windows gives the process a console to write to. Defaults
# to ON for a Debug build and OFF otherwise — "console by default in debug, by
# option in release". The persisted SOpt::LogConsole, then SMARAGD_LOG_CONSOLE in
# the environment, then --log-console/--no-log-console each override it.
if(CMAKE_BUILD_TYPE STREQUAL "Debug" OR NOT CMAKE_BUILD_TYPE)
    set(SMARAGD_LOG_CONSOLE_DEFAULT_INIT ON)
else()
    set(SMARAGD_LOG_CONSOLE_DEFAULT_INIT OFF)
endif()
option(SMARAGD_LOG_CONSOLE_DEFAULT
    "Tee the log to stderr unless overridden (default: ON for Debug builds)"
    ${SMARAGD_LOG_CONSOLE_DEFAULT_INIT})
message(STATUS "Smaragd: log console default is ${SMARAGD_LOG_CONSOLE_DEFAULT}")

# PUBLIC so the smaragd executable (main.cpp) inherits it along with app_ui.
target_compile_definitions(app_ui PUBLIC
    SMARAGD_LOG_CONSOLE_DEFAULT=$<BOOL:${SMARAGD_LOG_CONSOLE_DEFAULT}>)

if(SMARAGD_WINDOWS AND NOT SMARAGD_WIN_CONSOLE)
    add_executable(smaragd WIN32 ${SMARAGD_MAIN_SOURCES})
elseif(SMARAGD_MACOS)
    add_executable(smaragd MACOSX_BUNDLE ${SMARAGD_MAIN_SOURCES})

    # The out-of-process plugin probe has to live INSIDE the bundle: the app
    # locates it as applicationDirPath()/smaragd_pluginprobe, which on macOS is
    # Contents/MacOS. Added BEFORE the codesign command below on purpose —
    # POST_BUILD steps run in the order they are declared, and dropping a file
    # into the bundle after --deep --sign would leave the sealed resources stale.
    if(TARGET smaragd_pluginprobe)
        add_custom_command(TARGET smaragd POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "$<TARGET_FILE:smaragd_pluginprobe>"
                    "$<TARGET_BUNDLE_DIR:smaragd>/Contents/MacOS/"
            COMMENT "Copying smaragd_pluginprobe into the app bundle"
        )
    endif()

    # The twtestclap fixture is resolved by qxa plugin cases through a RELATIVE
    # path against QCoreApplication::applicationDirPath() (SPluginSlot::
    # resolveModulePath). On macOS that directory is Contents/MacOS INSIDE the
    # bundle, whereas tw303a drops the fixture next to the .app (build/bin) — so
    # it must be copied in here as well, or every plugin qxa case loads a
    # transparent Missing placeholder and its audio assertions fail. Same
    # before-codesign ordering rule as the probe above. Flat .clap dylib: the
    # macOS loader now dlopens a plain-file .clap directly (twclapmodule.cc).
    if(TARGET twtestclap)
        add_custom_command(TARGET smaragd POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "$<TARGET_FILE:twtestclap>"
                    "$<TARGET_BUNDLE_DIR:smaragd>/Contents/MacOS/twtestclap.clap"
            COMMENT "Copying the twtestclap fixture into the app bundle (qxa cases)"
        )
    endif()

    # ...AND THE VST3 FIXTURE, for exactly the same reason and with exactly the
    # same consequence when it is missing (QBX-127). It was not copied, so on
    # macOS every qxa case naming `twtestvst3.vst3` resolved nothing, the slot
    # ran the transparent placeholder, and the render came out at unity:
    #
    #   [vst3] no loadable binary in 'twtestvst3.vst3'
    #   [slot] could not instantiate the plugin; the slot ... is MISSING
    #
    # automation_plugin_param read RMS 0.230956 where it wanted 0.115478 -- the
    # ungained level, exactly -- and instrument_sine_render failed the same way.
    # The file itself was fine all along (a Mach-O 64-bit bundle arm64 sitting in
    # build/bin); nothing ever put it where applicationDirPath() looks.
    #
    # THE THIRD CASE IS THE WARNING. plugin_restart_no_livelock names the same
    # fixture and PASSED throughout, because a transparent placeholder is a
    # perfectly good way to not live-lock. A missing fixture does not always
    # announce itself as a failure; it can also quietly turn a case vacuous.
    if(TARGET twtestvst3)
        add_custom_command(TARGET smaragd POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "$<TARGET_FILE:twtestvst3>"
                    "$<TARGET_BUNDLE_DIR:smaragd>/Contents/MacOS/twtestvst3.vst3"
            COMMENT "Copying the twtestvst3 fixture into the app bundle (qxa cases)"
        )
    endif()

    # Code-sign app with microphone entitlements after building
    add_custom_command(TARGET smaragd POST_BUILD
        COMMAND codesign --force --deep --sign -
                --entitlements "${CMAKE_CURRENT_SOURCE_DIR}/smaragd.entitlements"
                "$<TARGET_BUNDLE_DIR:smaragd>"
        COMMENT "Code-signing smaragd with microphone entitlements"
    )
else()
    add_executable(smaragd ${SMARAGD_MAIN_SOURCES})
endif()

if(SMARAGD_MACOS)
    set_target_properties(smaragd PROPERTIES
        MACOSX_BUNDLE_GUI_IDENTIFIER "dev.tweggen.smaragd"
        MACOSX_BUNDLE_BUNDLE_NAME "Smaragd"
        # Derived from project(), not written twice (plan 50 M5): these are
        # the versions Finder and the host show, so a drift between them and
        # project() is the one a user would see first.
        MACOSX_BUNDLE_BUNDLE_VERSION "${SMARAGD_BUNDLE_VERSION}"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${SMARAGD_BUNDLE_SHORT_VERSION}"
    )
endif()

target_link_libraries(smaragd
    PRIVATE
        app_ui app_objects app_core app_model
)

# Not a link dependency — a SEPARATE executable the app spawns at scan time
# (proposal 08 M2). Declared so building just the `smaragd` target still produces
# it; without it the app silently falls back to in-process probing, i.e. loses
# its crash isolation, which is the kind of regression nobody notices.
if(TARGET smaragd_pluginprobe)
    add_dependencies(smaragd smaragd_pluginprobe)
endif()

# The macOS POST_BUILD above copies the twtestclap fixture into the bundle before
# codesigning; make it exist first. Only relevant on macOS (the copy is gated by
# SMARAGD_MACOS), harmless elsewhere.
if(SMARAGD_MACOS AND TARGET twtestclap)
    add_dependencies(smaragd twtestclap)
endif()
if(SMARAGD_MACOS AND TARGET twtestvst3)
    add_dependencies(smaragd twtestvst3)
endif()

# Auto-deploy Qt runtime DLLs / plugins next to smaragd.exe on Windows
# (and the .app bundle on macOS) so the binary launches without a manual
# windeployqt step. Opt out with -DAUTO_DEPLOY_QT=OFF.
option(AUTO_DEPLOY_QT
    "Run windeployqt / macdeployqt after building smaragd" ON)

if(AUTO_DEPLOY_QT AND (SMARAGD_WINDOWS OR SMARAGD_MACOS))
    # windeployqt / macdeployqt live next to qmake in the Qt bin dir.
    get_target_property(_qt_qmake Qt${QT_VERSION_MAJOR}::qmake IMPORTED_LOCATION)
    get_filename_component(_qt_bin_dir "${_qt_qmake}" DIRECTORY)

    if(SMARAGD_WINDOWS)
        find_program(DEPLOYQT_EXECUTABLE windeployqt HINTS "${_qt_bin_dir}")
        set(DEPLOYQT_ARGS --no-translations --no-system-d3d-compiler --no-opengl-sw)
    else()
        find_program(DEPLOYQT_EXECUTABLE macdeployqt HINTS "${_qt_bin_dir}")
        set(DEPLOYQT_ARGS "")
    endif()

    if(DEPLOYQT_EXECUTABLE)
        if(SMARAGD_MACOS)
            # macdeployqt expects the .app bundle directory, not the executable
            set(_DEPLOY_TARGET "$<TARGET_BUNDLE_DIR:smaragd>")
        else()
            # windeployqt expects the executable path
            set(_DEPLOY_TARGET "$<TARGET_FILE:smaragd>")
        endif()

        add_custom_command(TARGET smaragd POST_BUILD
            COMMAND "${DEPLOYQT_EXECUTABLE}" ${DEPLOYQT_ARGS} "${_DEPLOY_TARGET}"
            COMMENT "Deploying Qt runtime alongside $<TARGET_FILE_NAME:smaragd>"
            VERBATIM
        )

        # windeployqt deploys only the platform plugin the APP needs — qwindows.
        # But every headless gate (the ~90 qxa cases via --test-case, plus
        # action_roundtrip_test / filepathref_test / preview_container_test) runs
        # with QT_QPA_PLATFORM=offscreen, and qoffscreen.dll is NOT deployed.
        # Its absence does not fail fast: Qt blocks in a "this application failed
        # to start" platform-plugin dialog that nobody can see in a headless run,
        # so each affected test burns its ENTIRE timeout (300 s) at ~0 s of CPU
        # instead of passing in ~0.05 s. That has cost real gate runs ten
        # minutes of pure timeout and reads as a suite problem rather than a
        # missing file, so deploy it here instead of leaving it to be
        # rediscovered.
        if(TARGET Qt${QT_VERSION_MAJOR}::QOffscreenIntegrationPlugin)
            add_custom_command(TARGET smaragd POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E make_directory
                        "$<TARGET_FILE_DIR:smaragd>/platforms"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "$<TARGET_FILE:Qt${QT_VERSION_MAJOR}::QOffscreenIntegrationPlugin>"
                        "$<TARGET_FILE_DIR:smaragd>/platforms/"
                COMMENT "Deploying the offscreen platform plugin (headless tests)"
                VERBATIM
            )
        else()
            message(WARNING
                "Qt${QT_VERSION_MAJOR}::QOffscreenIntegrationPlugin was not found, so "
                "qoffscreen.dll cannot be deployed. Headless tests that set "
                "QT_QPA_PLATFORM=offscreen will HANG until their timeout rather "
                "than fail fast. Copy it next to the binary by hand: "
                "<QtPrefix>/plugins/platforms/qoffscreen.* -> "
                "build/bin/platforms/.")
        endif()
    else()
        message(WARNING
            "AUTO_DEPLOY_QT is ON but the deploy tool was not found in "
            "${_qt_bin_dir}. The binary will need its Qt DLLs supplied "
            "manually (PATH or copy).")
    endif()
endif()

# vcpkg render deps (libsndfile/libvorbis/libogg and their codec DLLs) are
# dynamic on the x64-mingw-dynamic triplet; copy them next to the exe so the
# binary stays self-contained (windeployqt handles only the Qt DLLs). Without
# this the exe silently fails to start after a clean build.
if(SMARAGD_WINDOWS AND DEFINED VCPKG_INSTALLED_DIR)
    file(GLOB _VCPKG_RUNTIME_DLLS "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin/*.dll")
    # Rubber Band was removed 2026-07-26 (GPL relicensing) — its DLL may
    # still sit in the shared vcpkg install for other projects, but it must
    # not be deployed next to a binary that no longer links it.
    list(FILTER _VCPKG_RUNTIME_DLLS EXCLUDE REGEX "rubberband")
    if(_VCPKG_RUNTIME_DLLS)
        add_custom_command(TARGET smaragd POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_VCPKG_RUNTIME_DLLS} "$<TARGET_FILE_DIR:smaragd>"
            COMMENT "Copying vcpkg runtime DLLs next to smaragd.exe"
            VERBATIM
        )
    endif()
endif()

# THE UNIT TESTS LIVE IN THE SMARAGD BINARY (QBX-471; the author's decision,
# convention `unit-tests-live-in-the-smaragd-binary`). Each test that needs the
# app layers used to be its own executable linking all four OBJECT libraries,
# i.e. a full copy of the app: ~320 MB apiece on Linux RelWithDebInfo, ~450 MB
# on Windows, 34 of them. Now each test's main() is a function
# smaragdUnitTest_<name>(argc, argv), compiled into smaragd, and ctest runs it
# as `smaragd --unit-test <name>` -- still one process per test, under the
# SAME ctest name and properties as before. main.cpp dispatches before it does
# anything else (no message handler, no SApplication, no settings path), so a
# test meets the process its own main() used to: it builds its own
# QApplication/QCoreApplication, or none.
#
#   smaragd_unit_test(<name> <source>)   -- compile <source> into smaragd and
#                                           register smaragdUnitTest_<name>
#
# The name table is GENERATED at the end of this file from these calls, so a
# test cannot be compiled in without being runnable, or registered without
# being compiled. Release builds contain the tests too, on purpose: there is
# no option that strips them. A new test that needs the app layers is added
# here, never as a new add_executable. Engine-only tests (tw303a, and
# utf8_audio_path_test below, which links only tw_sinks/tw_analysis) stay
# separate executables: they are small and do not copy the app.
set(SMARAGD_UNIT_TESTS "")
set(SMARAGD_UNIT_TEST_SOURCES "")
macro(smaragd_unit_test _name _src)
    list(APPEND SMARAGD_UNIT_TESTS ${_name})
    list(APPEND SMARAGD_UNIT_TEST_SOURCES ${_src})
endmacro()

# Action round-trip test (Phase 0 of action scripts): verify all actions
# can serialize and deserialize without loss.
smaragd_unit_test(action_roundtrip_test testkit/src/action_roundtrip_test.cpp)

# It was BUILT but never registered, so `ctest` never ran it: three milestones
# of new action verbs went in without the round-trip audit ever gating anything
# (proposal 08 M5). It needs a QApplication for the widget-owning verbs' static
# registrars, and offscreen so it never touches a display.
add_test(NAME action_roundtrip_test COMMAND smaragd --unit-test action_roundtrip_test)
set_tests_properties(action_roundtrip_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The same binary on a POISONED heap (QBX-299, the pattern of QBX-288's
# qxa.poisoned_heap.* cases in smaragd/CMakeLists.txt). glibc's
# malloc.perturb=65 fills every freed block with 0x41 and every new one with
# 0xbe; tcache_count=0 is needed with it, because the tcache fast path hands a
# block back without perturbing it. isLaneAddressed() wrote a QDom refcount into
# a document private that had already been freed, and this run aborted on it
# every time ("malloc(): unsorted double linked list corrupted") while the plain
# run passed, and so did an ENABLE_ASAN build: the write is inside libQt6Xml,
# which ASan does not instrument. A use-after-free whose writer is a system
# library is caught by this variant and by nothing else in the suite. Linux
# only: the tunable is glibc's.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_test(NAME poisoned_heap.action_roundtrip_test COMMAND smaragd --unit-test action_roundtrip_test)
    set_tests_properties(poisoned_heap.action_roundtrip_test PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;GLIBC_TUNABLES=glibc.malloc.perturb=65:glibc.malloc.tcache_count=0")
endif()

# External-file path encoding (project-relative / "~" / absolute). Pure path
# arithmetic over app_model, so it needs no project, no audio and no display —
# but it links all four layers because app_model is an OBJECT library whose
# static registrars pull in the rest.
smaragd_unit_test(filepathref_test testkit/src/filepathref_test.cpp)
add_test(NAME filepathref_test COMMAND smaragd --unit-test filepathref_test)
set_tests_properties(filepathref_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Media browser Size-column formatting (mediaBrowserFormatSize, task item k):
# at most 3 significant digits plus an optional k/M/G suffix. Pure string
# arithmetic over app_ui — no project, no audio and no display — but it links
# all four layers for the same reason filepathref_test does (app_model is an
# OBJECT library whose static registrars pull in the rest).
smaragd_unit_test(mediabrowser_size_test testkit/src/mediabrowser_size_test.cpp)
add_test(NAME mediabrowser_size_test COMMAND smaragd --unit-test mediabrowser_size_test)
set_tests_properties(mediabrowser_size_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# SPluginNativeEditor::clampOntoAScreen (proposal 33 D2). A remembered editor
# geometry restored blind is the classic multi-monitor bug -- the window comes
# back on a screen that is no longer plugged in, off screen, unreachable, and on
# Windows not even reported. That cannot be reproduced by hand without
# unplugging a monitor, so the clamp is a pure function of (rect, screens) and
# this pins it. Needs a QGuiApplication for QScreen, hence offscreen; links all
# four layers for the reason mediabrowser_size_test does.
smaragd_unit_test(plugin_editor_geometry_test pluginui/tests/plugin_editor_geometry_test.cpp)
add_test(NAME plugin_editor_geometry_test COMMAND smaragd --unit-test plugin_editor_geometry_test)
set_tests_properties(plugin_editor_geometry_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# SSecretStore (proposal 38 GATE 5a, §B.8): store/retrieve/delete round trips,
# byte-exact non-ASCII+NUL secrets, the ciphertext-not-plaintext + DPAPI-salts
# checks, the `none`/`memory` no-INI-write checks, and the Undecryptable
# failure modes (corrupt blob, foreign/uncompiled scheme tag) — never the
# platform cryptography itself. Constructs its OWN private-temp-file QSettings
# and never references SSettings::instance() (AC 6a), so unlike the two
# RUN_SERIAL qxa cases in gate 5b that DO touch the shared smaragd.ini, this
# binary needs no RUN_SERIAL and is safe under `ctest -j4`.
# QBX-101: the dB tick scale on SLevelMeter, read off the PAINTED image of a
# real meter (a describe() of the computed positions cannot see a paint bug).
smaragd_unit_test(levelmeter_ticks_test timeline/tests/levelmeter_ticks_test.cpp)
add_test(NAME levelmeter_ticks_test COMMAND smaragd --unit-test levelmeter_ticks_test)
set_tests_properties(levelmeter_ticks_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Proposal 49 M0 (AC0.2): the ONE pan-control spelling, app/timeline/spanscale.h
# -- tick <-> value round trip, text, clamps. Header-only arithmetic plus a
# QString, but it reaches the header through app_ui's include directories like
# every other timeline test.
smaragd_unit_test(panscale_test timeline/tests/panscale_test.cpp)
add_test(NAME panscale_test COMMAND smaragd --unit-test panscale_test)
set_tests_properties(panscale_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# QBX-354: the track head's state-button colours, app/timeline/sstatebutton.h
# -- every letter >= 4.5:1 on its face in every state (hover, pressed and all
# six automation modes included), and the sheet a button carries reads back
# (SStateButton::painted, the head's `ink=` seam) as exactly that table.
smaragd_unit_test(statebutton_ink_test timeline/tests/statebutton_ink_test.cpp)
add_test(NAME statebutton_ink_test COMMAND smaragd --unit-test statebutton_ink_test)
set_tests_properties(statebutton_ink_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# QBX-237: follow-the-playhead's ONE decision, app/timeline/sfollowplayhead.h.
# Header-only and pure; each of its conditions is checked inside the region
# every other condition allows, so a case can fail for that condition alone.
smaragd_unit_test(followplayhead_test timeline/tests/followplayhead_test.cpp)
add_test(NAME followplayhead_test COMMAND smaragd --unit-test followplayhead_test)
set_tests_properties(followplayhead_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# THE CAPTURE-NAME TEST (plan 53 §6.3, P6 / QBX-184). A pure function over a
# string, and the one part of the unused-recordings scan NO .qxa can reach: the
# DISK half needs a project DIRECTORY with captures in it, and a scripted run
# has an untitled project whose captures go to the test output dir instead.
# Measured -- with the regex replaced by the substring "track", every case in
# the suite still passed. A loose test offers to bin a file the user named, so
# the cases are mostly negative.
smaragd_unit_test(recordingfiles_test model/tests/recordingfiles_test.cpp)
add_test(NAME recordingfiles_test COMMAND smaragd --unit-test recordingfiles_test)
set_tests_properties(recordingfiles_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# THE DRUM-KIT PLANNER (QBX-351): the filename classifier and the variant,
# overflow and free-key rules of map-drum-folder, a pure function over
# INVENTED names (the author's legal rule: no name from a real pack). The .qxa
# gate (sampler_drum_map) maps one generated folder; this covers every role the
# vocabulary claims and every ambiguity rule, which no one folder can.
smaragd_unit_test(drumkitmap_test objects/sampler/tests/drumkitmap_test.cpp)
add_test(NAME drumkitmap_test COMMAND smaragd --unit-test drumkitmap_test)
set_tests_properties(drumkitmap_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# THE DRUM-KIT AUDIO FALLBACK (QBX-351, stage 2): sdrumaudio's features and
# family rules over SYNTHESISED hits (drumsynth.h; no third-party sound), the
# held-out accuracy and confusion matrix the PR states, and the planner's
# threshold: a name that classifies is never overridden by its sound.
smaragd_unit_test(drumaudio_test objects/sampler/tests/drumaudio_test.cpp)
add_test(NAME drumaudio_test COMMAND smaragd --unit-test drumaudio_test)
set_tests_properties(drumaudio_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The routing graph (proposal 55 D7, M0 AC0.3): a pure graph over opaque node
# identities, driven over synthetic graphs with all four edge kinds -- aux and
# key as stub edges, since no model carries them before M2 and M4.
smaragd_unit_test(routinggraph_test model/tests/routinggraph_test.cpp)
add_test(NAME routinggraph_test COMMAND smaragd --unit-test routinggraph_test)
set_tests_properties(routinggraph_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The model's deletion path (QBX-306): removeRef() posts a re-checking functor
# instead of deleteLater() (once-only on Qt 6.11, so a swallowed one leaked the
# object), the revalidator's last unpin -- on a raw std::thread inside a
# twQtFreeScope -- constructs no QObject, and SObject::drainPendingDeletes()
# (the shell's teardown and drain-pending-deletes) collects plain, resurrected
# and unpinned objects. No verb can schedule the pin/zero/unpin race, and a .qxa
# cannot separate the drain from the runner's processEvents(), so the gate
# drives it by hand.
smaragd_unit_test(reval_rearm_test testkit/src/reval_rearm_test.cpp)
add_test(NAME reval_rearm_test COMMAND smaragd --unit-test reval_rearm_test)
set_tests_properties(reval_rearm_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The stale-INI plugin search-path merge (fix/mac-vst3-loading). A pure
# function over two string lists, so it needs no QSettings and no platform --
# the test states the macOS/Windows default shapes itself.
smaragd_unit_test(plugin_search_paths_test shell/tests/plugin_search_paths_test.cpp)
add_test(NAME plugin_search_paths_test COMMAND smaragd --unit-test plugin_search_paths_test)
set_tests_properties(plugin_search_paths_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# QBX-294: never relaunch into full screen. The two pure functions of
# app/shell/swindowgeometry.h, judged against blobs Qt itself writes and
# restores on never-shown widgets; the SMainWindow call sites are gated by
# window_layout_fullscreen.qxa.
smaragd_unit_test(window_geometry_test shell/tests/window_geometry_test.cpp)
add_test(NAME window_geometry_test COMMAND smaragd --unit-test window_geometry_test)
set_tests_properties(window_geometry_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

smaragd_unit_test(secret_store_test shell/tests/secret_store_test.cpp)
add_test(NAME secret_store_test COMMAND smaragd --unit-test secret_store_test)
set_tests_properties(secret_store_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The CONTAINER branch of SObject::straightCalcPreviewData(): a preview built
# from a live sub-arrangement reads FROZEN PAGES (chained, page-aligned) rather
# than seeking the live component per preview window. Values, page-boundary
# indexing, state chaining and the reposition count are all asserted against a
# synthetic component — the paint path is otherwise the only consumer, and a
# screenshot cannot localise any of them. Needs a QApplication (offscreen) for
# the app object libraries' static registrars, like the two tests above.
# Proposal 44 C5 (AC5.3 / AC5.4): the pose seam's one new branch. A C++ test
# because both halves are questions about ONE function given TWO snapshots that
# differ in exactly one field -- a script cannot construct an SFeelFlowUiData,
# only reach a pose through a real analysis, which would make the comparison
# depend on the analysis rather than on the branch.
smaragd_unit_test(feelflow_pose_test testkit/src/feelflow_pose_test.cpp)
add_test(NAME feelflow_pose_test COMMAND smaragd --unit-test feelflow_pose_test)
set_tests_properties(feelflow_pose_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

smaragd_unit_test(preview_container_test testkit/src/preview_container_test.cpp)
add_test(NAME preview_container_test COMMAND smaragd --unit-test preview_container_test)
set_tests_properties(preview_container_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# QBX-463: SCut::getSnapshot()'s try-lock FALLBACK copies lastGoodSnapshot_
# under its own lock, never while another thread (holding mutex()) assigns it.
# A writer alternates two self-consistent grain states and publishes each with
# getSnapshotBlocking(); the reader hammers getSnapshot() and counts torn
# copies. A race, so it is a count over many rounds (objects/cut CONTRACT inv. 1).
smaragd_unit_test(scut_snapshot_race_test testkit/src/scut_snapshot_race_test.cpp)
add_test(NAME scut_snapshot_race_test COMMAND smaragd --unit-test scut_snapshot_race_test)
set_tests_properties(scut_snapshot_race_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The COLLECT SEAM (proposal 39 M1): SObjectRenderer::collectEnvelope() hands
# out exactly the probes the renderer DRAWS - through the link-start fold, a
# cut's slip, and loop tiling, each repetition into its own pixel span. The
# painted side is read back out of a 256-tall QImage (y = 127 - value at that
# height), so the two ends are measured against each other rather than against
# a re-run of one of them. Sibling of preview_container_test; needs a
# QApplication (offscreen) for the app object libraries' static registrars.
#
# Since M2 it also carries THE rule gate (proposal 39 M2): the drawn pixels are
# the collected probes no matter what fader the link's PARENT object holds. That
# one has to live here rather than in a .qxa, because the collect half never
# carried the volume multiply and a script reading through collectEnvelope
# cannot see it - only the pixels can.
smaragd_unit_test(preview_envelope_test testkit/src/preview_envelope_test.cpp)
add_test(NAME preview_envelope_test COMMAND smaragd --unit-test preview_envelope_test)
set_tests_properties(preview_envelope_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
# The project's CHANNEL COUNT as project data (proposal 36 M1): the default,
# the legacy warn-and-default, the round trip, and â€” the reason it is a test and
# not a code review â€” that set-project-channels and its undo make NO
# STrack::setNBusses call. M1 is inaudible on purpose, and only instrumentation
# can fail when that stops being true. Same shape as the three tests above.
# Proposal 56 Q0.4 and Q0.q2: a NassauDigital slot on a REAL SProject/STrack
# against a StubAppContext (project_channels_test's shape). Q0.4: the project
# document grows by < 1 KiB when a 10 MiB sample is installed (the slot's state
# is a reference). Q0.q2: 2 -> 1 project channels rebuilds the plugin, and the
# render after it is exactly the GenFold of the render before (the slot's
# instance initializer, invariant 4).
smaragd_unit_test(sampler_slot_test testkit/src/sampler_slot_test.cpp)
add_test(NAME sampler_slot_test COMMAND smaragd --unit-test sampler_slot_test)
set_tests_properties(sampler_slot_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

smaragd_unit_test(project_channels_test testkit/src/project_channels_test.cpp)
add_test(NAME project_channels_test COMMAND smaragd --unit-test project_channels_test)
set_tests_properties(project_channels_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# QBX-145: SRenderProgressDialog POLLS the RenderSession and leaves its
# onComplete/onProgress alone. The old dialog overwrote the caller's onComplete
# (SApplication::startRender's resume of the background lane and the live
# monitor) after the render thread had started; this renders a real SProject's
# root to a temp WAV under the dialog and checks the caller's callback still
# fires and the dialog ends on "Close". Same shape as project_channels_test.
smaragd_unit_test(render_progress_dialog_test testkit/src/render_progress_dialog_test.cpp)
add_test(NAME render_progress_dialog_test COMMAND smaragd --unit-test render_progress_dialog_test)
set_tests_properties(render_progress_dialog_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# QBX-152: SRenderAction reports the render's OUTCOME. It used to wait for the
# session to stop and then check only that the output file existed, so a writer
# that failed mid-stream -- leaving a partial file -- passed a .qxa <render>.
# This drives SRenderAction::apply() over a real SProject's root and a real
# RenderSession whose writer fails after its first write (the QBX-145 seam,
# RenderSession::setWriterFactory), and asserts the rejection and its warning.
# Same shape as render_progress_dialog_test.
smaragd_unit_test(render_action_test testkit/src/render_action_test.cpp)
add_test(NAME render_action_test COMMAND smaragd --unit-test render_action_test)
set_tests_properties(render_action_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# QBX-144: SRenderDialog defaults its output to <projectdir>/<projectname>.wav
# and resolves a relative entry against the project's directory, never the
# process's working directory; resolvedOutputPath() is what Browse... opens on.
# Same shape as render_progress_dialog_test.
smaragd_unit_test(render_dialog_test testkit/src/render_dialog_test.cpp)
add_test(NAME render_dialog_test COMMAND smaragd --unit-test render_dialog_test)
set_tests_properties(render_dialog_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# QBX-153: SRenderDialog offers MP3 only for a project MP3 can carry (one or
# two channels, an MPEG rate, an encoder in libsndfile) and otherwise greys it
# out with the probe's reason as the tooltip. One dialog per project shape;
# the radios are found by object name. Same shape as render_dialog_test.
smaragd_unit_test(render_dialog_mp3_test testkit/src/render_dialog_mp3_test.cpp)
add_test(NAME render_dialog_mp3_test COMMAND smaragd --unit-test render_dialog_mp3_test)
set_tests_properties(render_dialog_mp3_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# QBX-151: a WAV written through SndfileWriter into a non-ASCII directory
# ("ä_ñ_日本") is read back by every file-opening entry point of tw/analysis --
# the readers behind the .qxa audio assertions, which opened their UTF-8 path
# with a bare sf_open and so, on Windows, the ANSI code page. In testkit
# because testkit is the one place that may include both tw/sinks and
# tw/analysis; it links only those two (no app layer, no display).
add_executable(utf8_audio_path_test testkit/src/utf8_audio_path_test.cpp)
target_link_libraries(utf8_audio_path_test PRIVATE tw_sinks tw_analysis)
add_test(NAME utf8_audio_path_test COMMAND utf8_audio_path_test)

# The clean-up confirmation (plan 53 §6.3, QBX-195). A unit test and not a
# .qxa because the dialog is MODAL: a --test-case run never opens one (it would
# hang), so a scripted run can reach the GESTURE but never the widget. Same
# split render_dialog_test makes.
smaragd_unit_test(cleanup_takes_dialog_test testkit/src/cleanup_takes_dialog_test.cpp)
add_test(NAME cleanup_takes_dialog_test COMMAND smaragd --unit-test cleanup_takes_dialog_test)
set_tests_properties(cleanup_takes_dialog_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The purge confirmation (QBX-319). A unit test for cleanup_takes_dialog_test's
# reason: a modal is never opened by a --test-case run, so the widget's own
# surface (one box per row, all off, Cancel default, OK disabled until a tick)
# is reachable only by constructing it.
smaragd_unit_test(purge_unused_clips_dialog_test testkit/src/purge_unused_clips_dialog_test.cpp)
add_test(NAME purge_unused_clips_dialog_test COMMAND smaragd --unit-test purge_unused_clips_dialog_test)
set_tests_properties(purge_unused_clips_dialog_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# SLaneFragment (proposal 41 M1): a path container with no track identity.
# AC1.1 (isPathContainer()/isLane() split, unity-sum twTrackMix), AC1.2
# (structural absence of fader/inserts/instrument/solo/arm/meters/automation),
# AC1.3 (serialize/load round trip, including an unresolvable child link) and
# AC1.4 (SCut windows it exactly as it windows a track). Same shape as
# project_channels_test: a real SProject/STrack/SCut/SLaneFragment against a
# StubAppContext, no display, no audio device.
# Proposal 48 M0: the ONE flattened lane walk and the ONE broadcast target
# rule. AC0.2 (the arranger's order is unchanged) and AC0.4 (D3a's "no visible
# lane sorts LAST" is PRESERVED) -- the latter over a multi-selection spanning
# a COLLAPSED folder, which nothing in the qxa suite covers.
smaragd_unit_test(laneorder_test testkit/src/laneorder_test.cpp)
add_test(NAME laneorder_test COMMAND smaragd --unit-test laneorder_test)
set_tests_properties(laneorder_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

smaragd_unit_test(fragment_test testkit/src/fragment_test.cpp)
add_test(NAME fragment_test COMMAND smaragd --unit-test fragment_test)
set_tests_properties(fragment_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The media SOURCE layer (proposal 38 gate 1): the async/id-tagged contract,
# supersession, cancel, main-thread delivery, and a source destroyed mid-walk.
# Three of its twelve ACs are greps over main/media's own sources (no
# std::thread, no widget include, the CONTRACT states its invariants), which is
# why the test is told where both trees are rather than guessing from argv[0].
smaragd_unit_test(media_source_test media/tests/media_source_test.cpp)
# Its two defines are scoped to its own translation unit (QBX-471): it is
# compiled into smaragd now, and no other source of the app may see them.
set_source_files_properties(media/tests/media_source_test.cpp PROPERTIES
    COMPILE_DEFINITIONS
        "SMEDIA_FIXTURE_DIR=\"${CMAKE_SOURCE_DIR}/tests/media\";SMEDIA_MODULE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/media\""
)
add_test(NAME media_source_test COMMAND smaragd --unit-test media_source_test)
set_tests_properties(media_source_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# THE ONE DECOMPRESSOR (plan 59 V4, QBX-361): smediaarchive::extractZip over
# archives the test GENERATES (app/testkit/stestzip.h) -- ordinary entries,
# the refused Deflate64 / encrypted / AES ones, zip slip, hidden entries,
# never-overwrite, a CRC mismatch, a symbolic link. media CONTRACT, "The one
# decompressor".
# It lives in testkit/src because the generated-zip writer is the testkit's
# (app/media may not include app/testkit).
smaragd_unit_test(media_archive_test testkit/src/media_archive_test.cpp)
add_test(NAME media_archive_test COMMAND smaragd --unit-test media_archive_test)
set_tests_properties(media_archive_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The media CACHE and the project copy (proposal 38 gate 3): the content key's
# stability and change detection, cache hit/miss, the per-writer temp, LRU
# eviction with the project PIN (trap T17), the disabled shape, the project
# copy's name sanitisation (T19) -- and AC 8, which RE-EXECS THIS BINARY four
# times (`--cache-child`) so that "two processes fetching one key leave one
# intact file" is a real two-process claim rather than two serialised writes on
# one thread. Same shape as qxa.instrument_render_determinism_xproc.
smaragd_unit_test(media_cache_test media/tests/media_cache_test.cpp)
add_test(NAME media_cache_test COMMAND smaragd --unit-test media_cache_test)
set_tests_properties(media_cache_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    TIMEOUT 300)

# The Nextcloud/WebDAV connector (proposal 38 gate 4): PROPFIND parsing, the
# BFS search's concurrency cap and truncation, GET with progress/cancel, error
# handling (401 does not retry, 404, a mid-body close), and a source destroyed
# with requests in flight -- all against the in-repo stub
# (main/testkit/src/swebdavstub.{h,cpp}), never a real server. UNIT-TEST ONLY:
# no account, no UI, no qxa case reaches this yet (gate 5c adds those behind a
# `media-webdav-stub` verb). The stub lives in main/testkit (not
# main/media/tests) because smaragd.exe itself starts one in gate 5c and
# links testkit already; this test reaches it through an explicit extra
# include dir since swebdavstub.h is not part of testkit's public
# include/app/testkit/ API.
smaragd_unit_test(webdav_source_test media/tests/webdav_source_test.cpp)
# The extra include dir and the defines are scoped to this one translation
# unit (QBX-471), not to smaragd: no other source of the app may reach
# testkit/src's private headers by a bare name.
set_source_files_properties(media/tests/webdav_source_test.cpp PROPERTIES
    INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/testkit/src"
    COMPILE_DEFINITIONS
        "SMEDIA_MODULE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/media\";SWEBDAV_TESTKIT_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/testkit/src\""
)
add_test(NAME webdav_source_test COMMAND smaragd --unit-test webdav_source_test)
set_tests_properties(webdav_source_test PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The --unit-test name table (QBX-471), generated from the smaragd_unit_test()
# calls above. Written through configure_file(COPYONLY) so an unchanged list
# does not touch the file and does not relink smaragd on a re-configure.
set(_smaragd_ut_sorted ${SMARAGD_UNIT_TESTS})
list(SORT _smaragd_ut_sorted)
set(_smaragd_ut_decls "")
set(_smaragd_ut_rows "")
foreach(_n IN LISTS _smaragd_ut_sorted)
    string(APPEND _smaragd_ut_decls "int smaragdUnitTest_${_n}( int argc, char **argv );\n")
    string(APPEND _smaragd_ut_rows "    { \"${_n}\", &smaragdUnitTest_${_n} },\n")
endforeach()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/sunittests_table.cpp.tmp"
"// GENERATED by smaragd/main/CMakeLists.txt from its smaragd_unit_test() calls
// (QBX-471). Do not edit.
#include \"sunittests.h\"

${_smaragd_ut_decls}
const SUnitTest kSUnitTests[] = {
${_smaragd_ut_rows}    { nullptr, nullptr }
};
")
configure_file("${CMAKE_CURRENT_BINARY_DIR}/sunittests_table.cpp.tmp"
               "${CMAKE_CURRENT_BINARY_DIR}/sunittests_table.cpp" COPYONLY)
set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/sunittests_table.cpp"
    PROPERTIES INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/shell/src")
target_sources(smaragd PRIVATE
    ${SMARAGD_UNIT_TEST_SOURCES}
    "${CMAKE_CURRENT_BINARY_DIR}/sunittests_table.cpp")

# A build directory from before QBX-471 still holds the old per-test
# executables (~450 MB each on Windows), and nothing would ever remove them:
# they are no longer outputs of any target. Delete them once, at configure,
# by their exact names in the runtime output directory and nowhere else.
foreach(_n IN LISTS SMARAGD_UNIT_TESTS)
    set(_stale "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/${_n}${CMAKE_EXECUTABLE_SUFFIX}")
    if(EXISTS "${_stale}" AND NOT IS_DIRECTORY "${_stale}")
        message(STATUS "QBX-471: removing the stale unit-test executable ${_stale}")
        file(REMOVE "${_stale}")
    endif()
endforeach()
