import QtQuick
import QtQuick.Controls
import QtQml.Models
import QtWayland.Compositor

Rectangle {
    id: desktop
    width: 1120; height: 760
    color: "#708b97"
    property int openMenu: -1
    property int openSubmenu: -1
    property var submenuEntries: []
    property real submenuY: 0
    // Control Strip module whose pop-up menu is open, and that module's rectangle.
    property string stripModule: ""
    property rect stripAnchor
    property string statusMessage: ""
    onStatusMessageChanged: if(statusMessage!=="")messageDialog.open()
    // Low battery, as a PowerBook's reserve-power warning: once at 10% and once at 5% while on
    // battery (the alert sound plays with the message). Plugging in re-arms both.
    property int batteryWarned: 101
    function checkBattery() {
        let battery=manager.battery
        if(!battery || !battery.present || battery.pluggedIn || battery.percent<0){batteryWarned=101;return}
        for(let level of [5,10]) if(battery.percent<=level && batteryWarned>level) {
            batteryWarned=level
            let left=battery.minutesRemaining>=0?" (about "+battery.minutesRemaining+" minutes left)":""
            statusMessage="Your battery is low: "+battery.percent+"%"+left+". Connect the power adapter soon, "+
                "or save your work; the computer will go to sleep when the battery runs out."
            return
        }
    }
    Connections {target:manager.battery;function onChanged(){desktop.checkBattery()}
                 Component.onCompleted:desktop.checkBattery()}
    property date clockTime: new Date()
    Timer {
        interval:1000;running:desktop.appearance.clock.visible!==false;repeat:true;triggeredOnStart:true
        onTriggered: {
            const now = new Date()
            const options = desktop.appearance.clock
            // Sample wall time each second, but refresh the bars only when their text can change.
            if (options.seconds || options.flash ||
                    Math.floor(now.getTime()/60000)!==Math.floor(desktop.clockTime.getTime()/60000) ||
                    now.getTimezoneOffset()!==desktop.clockTime.getTimezoneOffset())
                desktop.clockTime=now
        }
    }
    // The menu bar clock, as Date & Time sets it (AppearanceSettings.clock). Flashing separators
    // are drawn in the menu bar's own colour every other second, so the time never shifts.
    function clockText(time, options, showDate) {
        let c=options||({})
        if(showDate)return Qt.formatDate(time,"dddd, MMMM d, yyyy")
        let separator=c.flash && time.getSeconds()%2?"<font color=\"#dddddd\">:</font>":":"
        // The hour by hand: Qt's "h" alone is a 24-hour hour; only a format with AP makes it 12-hour.
        let hours=time.getHours()
        let parts=[c.hours24?(hours<10?"0":"")+hours:String(hours%12||12),Qt.formatTime(time,"mm")]
        if(c.seconds)parts.push(Qt.formatTime(time,"ss"))
        let text=parts.join(separator)+(c.hours24?"":(hours<12?" AM":" PM"))
        let day=(c.weekday?Qt.formatDate(time,"ddd")+" ":"")+(c.date?Qt.formatDate(time,"MMM d")+" ":"")
        return (day?day+" ":"")+text
    }
    // Clicking the clock shows the date for a few seconds, as in Mac OS 9.
    property bool clockShowsDate:false
    Timer {id:clockDate;interval:4000;onTriggered:desktop.clockShowsDate=false}
    readonly property bool multipleMenuBars: menuOutputs.length > 1
    readonly property var menuOutputs: {
        const outputs=manager.displayOutputs
        if(!manager.mirroredDisplays && outputs.length)return outputs
        const area=manager.primaryDisplayRect
        return [{name:outputs.find(function(o){return o.primary})?.name || "",primary:true,
                 x:area.x,y:area.y,width:area.width,height:area.height}]
    }
    property int monitorRevision: 0
    property int menuBarRevision: 0
    property string menuOutput: ""
    property var trackedMenuContext: null
    property string trackedBarKind: ""
    property var shellSelections: ({})
    property var switcherPositions: ({})
    onMultipleMenuBarsChanged: {
        initializeSwitcherPositions()
    }
    function initializeSwitcherPositions() {
        if(!multipleMenuBars || !appearance)return
        const primary=menuOutputs.find(function(o){return o.primary})
        if(primary && switcherPositions[primary.name]===undefined)
            switcherPositions=Object.assign({},switcherPositions,{[primary.name]:appearance.switcher})
    }
    readonly property var menuBar: barFor(menuOutput)
    readonly property var menuArea: menuBar ? menuBar.output : manager.primaryDisplayRect
    readonly property var menuContext: contextFor(menuOutput)
    property var broker: menuContext.broker || manager.menuBroker
    function contextFor(output) {
        const revision = monitorRevision // A native window/focus/topology change invalidates this lookup.
        return multipleMenuBars && output ? manager.monitorContext(output)
            : {desktop:manager.desktopActive,window:manager.activeWindowId,broker:manager.menuBroker}
    }
    function barFor(output) {
        const revision=menuBarRevision
        let primary=null
        for(let i=0;i<menuBars.count;++i) {
            const bar=menuBars.itemAt(i)
            if(!bar)continue
            if(bar.output.name===output)return bar
            if(bar.output.primary)primary=bar
        }
        return primary
    }
    function placementForOutput(output) {
        const screen=menuOutputs.find(function(o){return o.name===output})
        return screen ? Qt.rect(screen.x,screen.y,screen.width,screen.height) : manager.primaryDisplayRect
    }
    function browseApplications(document) {
        if(applicationBrowser.visible || manager.shellModal)return
        applicationBrowser.placementOutput=document ? "" : manager.pointerOutput()
        applicationBrowser.browse(document)
    }
    function shellForOutput(output,context) {
        if(!multipleMenuBars || !output)return currentShellWindow()
        const shell=shellSelections[output]
        return context.desktop && shell && shell.visible && (!shell.workspaceMember ||
            (shell.workspaceMember.screen===output && !shell.workspaceMember.away)) ? shell : null
    }
    function selectDesktopAt(x,y) {
        if(!manager.activateDesktopAt(Math.round(x),Math.round(y)))return false
        if(multipleMenuBars) {
            const output=manager.outputAt(Math.round(x),Math.round(y))
            shellSelections=Object.assign({},shellSelections,{[output]:null})
            forceActiveFocus()
        }
        return true
    }
    function switcherState(output) {
        return multipleMenuBars ? switcherPositions[output] || {visible:false,x:0,y:0} : appearance.switcher
    }
    function saveSwitcher(output,shown,x,y) {
        const bar=barFor(output)
        if(!multipleMenuBars || (bar && bar.output.primary))appearance.setSwitcher(shown,x,y)
        if(multipleMenuBars)switcherPositions=Object.assign({},switcherPositions,{[output]:{visible:shown,x:x,y:y}})
    }
    property var exportPopup: null
    property int exportedRoot: -1
    property double exportedGeneration: -1
    property var desktopFiles: manager.desktopItems
    property var appearance: manager.appearance
    // General Controls ▸ Menu Bar Size (Lily Hewitt, 2026-11-09): the bar, its menus and the Control
    // Strip keep their measured 9.2.2 layout and are enlarged together, 100-150 percent.
    readonly property real barScale: (appearance.general.barSize || 100) / 100
    readonly property real barRight: menuArea.x + menuArea.width
    // A menu's top edge overlaps the bar's black lower border, as in 9.2.2.
    readonly property real barBottom: menuArea.y + 19 * barScale
    // Mac OS 9 highlights menu titles and items with the Appearance accent: blue-violet by
    // default, or the graphite variation (sampled from 9.2 captures; historical review F01/F10).
    readonly property color menuAccent: desktop.appearance.accent==="blue" ? "#333399" : desktop.appearance.accentColor
    readonly property color menuHighlightLight: desktop.appearance.accent==="blue" ? "#6666cc" : Qt.lighter(menuAccent,1.5)
    readonly property color menuHighlightDark: desktop.appearance.accent==="blue" ? "#000088" : Qt.darker(menuAccent,1.5)
    readonly property bool menuFontBold: desktop.appearance.fontFamily.toLowerCase()!=="charcoal"
    property bool menuKeyboardMode:false
    property int menuSelection:-1
    property int submenuSelection:-1
    property bool navigatingSubmenu:false
    // The desktop picture on each monitor by itself (Lily Hewitt, 2026-11-06: one picture spread across
    // two monitors looked wrong), or the monitor's own picture (AppearanceSettings.monitorPictures).
    // The first is "desktop-wallpaper"; the others add their output's name.
    readonly property var wallpaperScreens: manager.displayOutputs.length > 0 ? manager.displayOutputs
        : [{name:"",x:0,y:0,width:desktop.width,height:desktop.height}]
    Repeater {
        model:desktop.wallpaperScreens
        Image {
            required property var modelData
            required property int index
            readonly property var own: modelData.name ? desktop.appearance.monitorPictures[modelData.name] : undefined
            readonly property string layout: own ? own.layout : desktop.appearance.wallpaperLayout
            objectName:index===0 ? "desktop-wallpaper" : "desktop-wallpaper-"+modelData.name
            x:modelData.x;y:modelData.y;width:modelData.width;height:modelData.height;clip:true
            source:own ? own.url : desktop.appearance.wallpaper
            fillMode:layout==="fit" ? Image.PreserveAspectFit : layout==="center" ? Image.Pad
                     : layout==="tile" ? Image.Tile : Image.PreserveAspectCrop
            asynchronous:true
            // A tiled pattern keeps its dots sharp.
            smooth:layout!=="tile"
            sourceSize:layout==="center" || layout==="tile"
                       ? Qt.size(0,0) : Qt.size(Math.min(4096,width*manager.hostScale),Math.min(4096,height*manager.hostScale))
        }
    }
    // The desktop's own windows on workspaces (WorkspaceMember.qml registers each), and the open
    // ones as the manager counts them for Alt-Tab and the Workspaces menu.
    property var workspaceMembers: []
    function shellWorkspaceWindows() {
        return workspaceMembers.filter(function(m){return m.window && m.window.visible && m.workspace>0})
            .map(function(m){return {screen:m.screen,workspace:m.workspace,name:m.name}})
    }
    function moveFrontWindowToWorkspace(number) {
        let shell=currentShellWindow()
        if(manager.desktopActive && shell && shell.workspaceMember)shell.workspaceMember.moveTo(number)
        else manager.moveWindowToWorkspace(number)
    }
    function currentShellWindow() {
        let window=frontShellWindow
        return window && window.visible && window.front ? window : null
    }
    function canCloseShellWindow() {
        let window=currentShellWindow()
        return window && (typeof window.close==="function" || typeof window.closeRequested==="function")
    }
    function applicationMenuRoots(providerMenus,blocked) {
        let roots=providerMenus.filter(function(m){return m.visible && !m.separator}).map(function(m){
            return {label:m.label,kind:"export",id:m.id,children:m.children,enabled:m.enabled && !blocked}})
        if(!roots.length)roots=[{label:"Edit",kind:"app-edit"},{label:"Window",kind:"window"},
                               {label:"Special",kind:"special"},{label:"Help",kind:"help"}]
        // Preserve provider roots/commands. Supply a File root only when absent.
        const fileIndex=roots.findIndex(function(m){return String(m.label).replace(/[_&]/g,"").trim().toLowerCase()==="file"})
        if(fileIndex<0)roots.unshift({label:"File",kind:"app-file"})
        else if(fileIndex>0)roots.unshift(roots.splice(fileIndex,1)[0])
        return roots
    }
    function makeBarEntries() { return barEntriesFor(menuOutput,menuContext) }
    function barEntriesFor(output,context) {
        let roots
        if(context.desktop) {
            // Sherlock adds its Find menu after Edit, as 9.2.2's (its Channels menu had only the Internet ones).
            const shell=shellForOutput(output,context)
            roots=shell ? [{label:"File",kind:"app-file"},{label:"Edit",kind:"desktop-edit"}]
                .concat(shell===sherlockWindow ? [{label:"Find",kind:"sherlock-find"}] : [])
                .concat([{label:"Window",kind:"window"},{label:"Help",kind:"help"}]) :
                [{label:"File",kind:"desktop-file"},{label:"Edit",kind:"desktop-edit"},{label:"View",kind:"desktop-view"},
                 {label:"Window",kind:"window"},{label:"Special",kind:"special"},{label:"Help",kind:"help"}]
        } else {
            roots=applicationMenuRoots((context.broker || manager.menuBroker).menus,(context.broker || manager.menuBroker).interactionBlocked)
        }
        return [{label:"◆",kind:"apple"}].concat(roots)
    }
    property var barEntries: makeBarEntries()
    onBarEntriesChanged: if(openMenu>=0 && trackedBarKind)Qt.callLater(reconcileMenuTitles)
    function reconcileMenuTitles() {
        if(openMenu<0)return
        if(trackedBarKind==="application")openMenu=barEntries.length
        else if(trackedBarKind==="keyboard")openMenu=barEntries.length+1
        else if(trackedBarKind && exportedRoot<0 && barEntries[openMenu]?.kind!==trackedBarKind)closeMenu()
    }
    function updateDesktopSize(){if(desktopFiles)desktopFiles.setViewport(width,height)}
    function isDesktopDropPoint(px, py) {
        if(!desktopFiles.acceptsPoint(px,py) || manager.shellModal || manager.menuOpen)return false
        let strip=desktopControlStrip
        if(strip.visible && px>=strip.x && px<strip.x+strip.width && py>=strip.y && py<strip.y+strip.height)return false
        return true
    }
    function isWindowPoint(px, py) {
        for(let i=0;i<windowFrames.count;++i){
            let frame=windowFrames.itemAt(i)
            if(frame && frame.visible && px>=frame.x && px<frame.x+frame.width && py>=frame.y && py<frame.y+frame.height)return true
        }
        return false
    }
    function showDesktopContext(px, py, selected) {
        closeMenu()
        if(manager.shellModal || !selectDesktopAt(px,py))return
        if(!selected)desktopFiles.clearSelection()
        let ready=!desktopFiles.busy
        let entries=selected ? [
            {label:"Open",action:"selection",enabled:ready},
            {label:"Open With…",action:"open-with",enabled:ready && desktopFiles.selectedDocument!==""},
            {separator:true},
            {label:"Get Info…",action:"get-info",enabled:desktopFiles.selectionCount===1},
            {separator:true},
            {label:"Rename…",action:"rename",enabled:ready && Boolean(desktopFiles.renameTarget.key)},
            {label:"Duplicate",action:"duplicate",enabled:ready && desktopFiles.canModifySelection},
            {separator:true},
            desktopFiles.selectedDrive!=="" ? {label:"Eject",action:"eject",enabled:manager.removableMedia.canEject(desktopFiles.selectedDrive)}
                                            : {label:"Move to Trash",action:"trash",enabled:ready && desktopFiles.canModifySelection}
        ] : [
            {label:"New Folder…",action:"new-folder",enabled:ready},
            {separator:true},
            {label:"Select All",action:"select-all",enabled:ready},
            {label:"Clean Up",action:"clean-up",enabled:ready},
            {label:"Open Desktop Folder",action:"desktop-folder",enabled:ready},
            {separator:true},
            {label:"Appearance…",action:"appearance",enabled:ready},
            {label:"Desktop Picture…",action:"desktop-picture",enabled:ready}
        ]
        manager.beginMenu()
        exportPopup=menuFactory.createObject(desktop,{rootMenu:true,objectName:"desktopContextMenu"})
        for(let entry of entries) {
            if(entry.separator){exportPopup.addItem(separatorFactory.createObject(exportPopup.contentItem));continue}
            let item=itemFactory.createObject(exportPopup.contentItem,{objectName:"context-"+entry.action,text:entry.label,enabled:entry.enabled})
            let action=entry.action
            item.triggered.connect(function(){desktop.dispatchShellCommand(action,0)})
            exportPopup.addItem(item)
        }
        exportPopup.popup(px,py)
    }
    function promptName(operation) {
        if(!manager.desktopActive || manager.shellModal || desktopFiles.busy)return
        let target=desktopFiles.renameTarget
        if(operation==="rename" && !target.key)return
        closeMenu()
        nameDialog.operation=operation
        nameDialog.targetKey=operation==="rename"?target.key:""
        nameDialog.title=operation==="rename"?"Rename":"New Folder"
        nameField.text=operation==="rename"?target.name:"untitled folder"
        nameDialog.open()
    }
    function dispatchShellCommand(action, applicationId) { dispatchBarCommand(action,applicationId,"",null) }
    function dispatchBarCommand(action, applicationId, output, expected) {
        if(output && multipleMenuBars) {
            const context=contextFor(output)
            if(!context.applications)return
            if(expected && !sameMenuTarget(output,expected)) { closeMenu(); return }
            if(action==="app") { closeMenu();activateListedApplication(applicationId,output);return }
            if(action==="hide" || action==="hide-others") { closeMenu();manager.hideMonitorApplication(output,action==="hide-others");return }
            if(action==="window") { closeMenu();manager.activateMonitorWindow(output,applicationId);return }
        }
        // Closing the menu destroys its delegates; finish in the root's scope.
        closeMenu()
        if(action==="hide")manager.hideApplication()
        else if(action==="hide-others")manager.hideOtherApplications()
        else if(action==="show-all")manager.showAllApplications()
        else if(action==="app")activateListedApplication(applicationId)
        else if(action==="keyboard-layout")manager.input.set("keyboard","layout",applicationId)
        else if(action==="launch-display")manager.setLaunchDisplay(applicationId.window,applicationId.output)
        else if(action==="window")manager.activate(applicationId,true)
        else if(action==="launch")manager.launchApplication(applicationId)
        else if(action==="control-strip")desktop.appearance.apply(desktop.appearance.shadeDuration,!desktop.appearance.controlStripVisible)
        else if(action==="quick-controls")quickControls.showControls()
        else if(action==="finder")manager.showFinder()
        else if(action==="close-active-window"){
            let shell=desktop.currentShellWindow()
            // A menu blink must not retarget Close to a newly activated window.
            if(applicationId && typeof applicationId==="object"){
                if(!manager.desktopActive || shell!==applicationId)return
            } else if(applicationId){manager.closeActiveWindow(applicationId);return}
            if(manager.desktopActive && shell){if(typeof shell.close==="function")shell.close();else if(typeof shell.closeRequested==="function")shell.closeRequested()}
            else if(!applicationId)manager.closeActiveWindow()
        }
        // Strip modules use the Quick Controls service so tests can substitute a fake helper.
        else if(action.startsWith("set-"))quickControls.service.set(action.slice(4),applicationId)
        else if(action==="status-activate")manager.statusItems.activate(applicationId)
        else if(action==="status-invoke"){let split=String(applicationId).lastIndexOf("#");manager.statusItems.invoke(applicationId.slice(0,split),parseInt(applicationId.slice(split+1)))}
        else if(action==="empty-trash")confirmEmptyTrash()
        else if(action==="erase-disk")manager.eraseDisk.describe(desktopFiles.selectedDrive)
        else if(action==="selection")desktopFiles.openSelected()
        else if(action==="open-with")manager.requestOpenDocument(desktopFiles.selectedDocument, true)
        else if(action==="desktop-folder")manager.launchFinder(desktopFiles.directory)
        else if(action==="select-all")desktopFiles.selectAll()
        else if(action==="clean-up")desktopFiles.cleanUp()
        else if(action==="new-folder")promptName("create")
        else if(action==="rename")promptName("rename")
        else if(action==="duplicate")desktopFiles.duplicateSelected()
        else if(action==="make-alias")desktopFiles.makeAliasSelected()
        else if(action==="print")manager.printing.printFiles(desktopFiles.selectedPaths())
        else if(action==="page-setup")pageSetupDialog.edit()
        else if(action==="finder-preferences")preferencesWindow.show()
        else if(action==="view-as")manager.finderPreferences.desktopButtons=applicationId==="buttons"
        else if(action==="view-options")desktopViewOptions.edit()
        else if(action==="show-balloons")manager.finderPreferences.balloons=!manager.finderPreferences.balloons
        else if(action==="print-desktop")manager.printing.printListing("Desktop",desktopFiles.listingSummary(),desktopFiles.listing())
        else if(action==="show-original")showOriginal()
        else if(action==="arrange")desktopFiles.arrange(applicationId)
        else if(action==="activate-desktop")manager.activateDesktop()
        else if(action==="label")desktopFiles.labelSelected(applicationId)
        else if(action==="trash")desktopFiles.trashSelected()
        else if(action==="get-info")showInfo()
        else if(action==="open")manager.launchFinder()
        else if(action==="terminal")manager.launchTerminal()
        else if(action==="puzzle")manager.launchPuzzle()
        else if(action==="snapshot")manager.launchSnapshot()
        else if(action==="app-store")manager.launchAppStore()
        else if(action==="screenshot")takeScreenshot()
        else if(action==="applications")browseApplications("")
        else if(action==="appearance")appearanceDialog.edit()
        else if(action==="desktop-picture")desktopPictureDialog.edit()
        else if(action==="monitors")monitorsPanel.edit()
        else if(action==="keychain-lock")manager.keychains.lock(applicationId)
        else if(action==="keychain-unlock")manager.keychains.unlock(applicationId)
        else if(action==="keychain-lock-all")manager.keychains.lockAll()
        else if(action==="default-printer")manager.printers.setDefault(applicationId)
        else if(action==="clipping")manager.clipboard.restore(applicationId)
        else if(action==="clear-clippings")manager.clipboard.clearHistory()
        else if(action==="camera-off")manager.camera.setOff(true)  // again while Off catches a camera still on
        else if(action==="camera-on" && manager.camera.off)manager.camera.setOff(false)
        else if(action==="display-mode")manager.setDisplayMode(applicationId.output,applicationId.width,applicationId.height,applicationId.refresh)
        else if(action==="network")networkPanel.edit()
        else if(action==="date-time")dateTimePanel.edit()
        else if(action==="keyboard")keyboardPanel.edit()
        else if(action==="menu-shortcuts")menuShortcutsDialog.edit()
        else if(action==="energy")energyPanel.edit()
        else if(action==="mouse")mousePanel.edit()
        else if(action==="fingerprints")fingerprintsPanel.edit()
        else if(action==="control-panels-window")controlPanels.show("")
        else if(action==="apple-menu-options")appleMenuOptionsPanel.edit()
        else if(action==="file-exchange")fileExchangePanel.edit()
        else if(action==="extensions-manager")extensionsManagerPanel.edit()
        else if(action==="numbers")numbersPanel.edit()
        else if(action==="control-strip-panel")controlStripPanel.edit()
        else if(action==="memory")memoryPanel.edit()
        else if(action==="startup-disk")startupDiskPanel.edit()
        else if(action==="speech")speechPanel.edit()
        else if(action==="location-manager")locationManagerPanel.edit()
        else if(action==="text")textPanel.edit()
        else if(action==="calculator")calculator.open()
        else if(action==="asset-importer")assetImporter.open()
        else if(action==="software-update")softwareUpdate.open()
        else if(action==="control-panel")classicControlPanel.open()
        else if(action==="note-pad")notePadWindow.open()
        else if(action==="scrapbook")scrapbookWindow.open()
        else if(action==="sherlock")sherlockWindow.open()
        else if(action==="favorites-folder")manager.launchFinder(manager.favoritesFolder())
        else if(action==="recent-documents-folder")manager.launchFinder(manager.recentDocumentsFolder())
        else if(action==="open-recent-document")manager.requestOpenDocument(applicationId)
        else if(action==="clear-recent-documents")manager.clearRecentDocuments()
        else if(action==="open-favorite"){if(manager.favorites().some(function(f){return f.target===applicationId && f.folder}))manager.launchFinder(applicationId);else manager.requestOpenDocument(applicationId)}
        else if(action==="add-to-favorites")manager.addFavorites(desktopFiles.selectedPaths())
        else if(action==="launcher")launcherWindow.openOnOutput(manager.pointerOutput())
        else if(action==="add-to-launcher")manager.addToLauncher(desktopFiles.selectedPaths())
        else if(action==="launcher-items")manager.launchFinder(manager.launcherFolder())
        else if(action==="system-profiler")systemProfilerWindow.open()
        else if(action==="sherlock-files")sherlockWindow.findBy(false)
        else if(action==="search-internet")sherlockWindow.searchInternet()
        else if(action==="sherlock-contents")sherlockWindow.findBy(true)
        else if(action==="key-caps")keyCapsWindow.open()
        else if(action==="sticky-new")newStickyNote()
        else if(action==="sticky-toggle")manager.stickies.setHidden(!manager.stickies.hidden)
        else if(action==="sound")soundPanel.edit()
        else if(action==="sound-output")soundPanel.service.chooseOutput(applicationId)
        else if(action==="show-workspace")manager.showWorkspace(applicationId)
        else if(action==="bluetooth")bluetoothPanel.edit()
        else if(action==="bluetooth-add")bluetoothPanel.addDevice()
        else if(action==="bluetooth-power")bluetoothPanel.service.setPowered(applicationId===1)
        else if(action==="bluetooth-toggle")bluetoothPanel.toggle(bluetoothPanel.find(bluetoothPanel.devices,applicationId))
        else if(action==="wifi-join")wifiAlert.service.connectNetwork(applicationId)
        else if(action==="wifi-disconnect")wifiAlert.service.disconnectNetwork()
        else if(action==="wifi-scan")wifiAlert.service.scan()
        else if(action==="wifi-forget"){let n=wifiNetworks().find(function(w){return w.path===applicationId})
            if(n){forgetWifiDialog.path=n.path;forgetWifiDialog.name=n.name;forgetWifiDialog.open()}}
        else if(action==="edit"){let active=manager.windowMenu().find(function(w){return w.active});if(active)desktop.editCommand(active.id,applicationId)}
        else if(action==="show-clipboard")showClipboard()
        else if(action==="copy-names")copySelectedNames()
        else if(action==="accessory-edit"){let w=desktop.editAccessory();if(w){w.edit(applicationId);w.forceActiveFocus()}}
        else if(action==="quit")manager.quitSession()
        else if(action==="eject")manager.removableMedia.eject(desktopFiles.selectedDrive)
        else if(action==="handheld-set")manager.handheld.set(applicationId.key,applicationId.value)
        else if(action==="handheld-builtin")manager.handheld.setControllerOn(applicationId===1)
        else if(action==="handheld")handheldPanel.edit()
        else if(action==="sleep")manager.sleepComputer()
        else if(action==="lock-screen")manager.lockScreen()
        else if(action==="game-mode")Qt.callLater(function(){
            manager.launchGameMode("",desktop.openShellApplications().map(function(w){return String(w.id).slice(6)}))})
        else if(action==="game-mode-add")gameModeWindow.open()
        else if(action==="restart")manager.restartComputer()
        else if(action==="shut-down")manager.shutDownComputer()
        else if(action==="about")aboutComputer.open()
        else if(action==="help")showHelp("welcome")
    }
    // Get Info windows, one per item (FS-G01): above the desktop icons, below application windows
    // (z 0.6 to 1), as Finder windows are.
    property var infoWindows: ({})
    property real infoOrder: 0.6
    Component {id:infoFactory;InfoWindow {}}
    // Edit menu commands for the application window with this id (see shellMenuEntries).
    signal editCommand(var id, int key)
    property var clipboardWindow: null
    function copySelectedNames() {
        let names=desktopFiles.selectedNames()
        if(names!=="" && manager.clipboard)manager.clipboard.copyText(names)
    }
    Component {id:clipboardFactory;ClipboardWindow {}}
    // Help Center: one modeless window, above application windows and under the menus like the
    // Clipboard. It opens by itself once, on a new account's first login (manager.takeWelcome).
    property var helpWindow: null
    Component {id:helpFactory;HelpWindow {}}
    function showHelp(topic) {
        if(!helpWindow) {
            let area=manager.primaryDisplayRect
            helpWindow=helpFactory.createObject(desktop,{z:4000,
                x:area.x+Math.max(8,Math.round((area.width-640)/2)),y:area.y+Math.max(30,Math.round((area.height-440)/3))})
            helpWindow.closeRequested.connect(function(){
                let window=desktop.helpWindow
                desktop.helpWindow=null
                window.destroy()
                manager.refocus()
            })
        }
        helpWindow.show(topic)
        helpWindow.forceActiveFocus()
    }
    // A newly installed account's first login also checks for a newer Platinum Dreams than the one
    // the installer carried (it keeps trying until the network answers).
    Timer {interval:1500;running:true;onTriggered:if(manager.takeWelcome()){desktop.showHelp("welcome");manager.softwareUpdate.checkAfterInstall()}}
    // Closing a desktop window (the Clipboard, Help, Get Info) gives the keyboard back to what is in
    // front (manager.refocus): the front application window, else the desktop. It used to go to the
    // desktop even with an application in front, which then took the next Command-V as its own.
    function showClipboard() {
        if(!manager.clipboard)return
        if(!clipboardWindow) {
            // Low on the left, two thirds of the screen wide, where the 9.2.2 Finder opens it (above
            // the Control Strip here). Every application shares this clipboard, so the window
            // floats above application windows, under the menus.
            let area=manager.primaryDisplayRect
            let width=Math.min(area.width-16,Math.round(area.width*0.675))
            clipboardWindow=clipboardFactory.createObject(desktop,{clipboard:manager.clipboard,width:width,height:180,z:4000,
                x:area.x+2,y:area.y+area.height-180-34})
            clipboardWindow.closeRequested.connect(function(){
                let window=desktop.clipboardWindow
                desktop.clipboardWindow=null
                window.destroy()
                manager.refocus()
            })
        }
        clipboardWindow.forceActiveFocus()
    }
    function raiseInfo(window) {
        infoOrder=Math.min(0.999,infoOrder+0.0001)
        window.z=infoOrder
    }
    // File ▸ Label: None and the seven colours, the selection's own ticked.
    function labelEntries() {
        const current=desktopFiles.selectionLabel()
        return [{text:"None",action:"label",id:0,name:"label-0",checked:current===0},{separator:true,action:"separator"}]
            .concat(desktopFiles.labelChoices().map(function(l){
                return {text:manager.finderPreferences.labelNames[l.index-1] || l.name,action:"label",id:l.index,name:"label-"+l.index,checked:current===l.index,swatch:l.color}}))
    }
    function showOriginal() {
        const target=desktopFiles.selectedAliasTarget
        if(!target)return
        if(!desktopFiles.selectPath(target))manager.launchFinder(target.slice(0,target.lastIndexOf("/")) || "/")
    }
    function showInfo() {
        let details=desktopFiles.selectedDetails()
        if(!details.key)return
        let open=infoWindows[details.key]
        if(open){raiseInfo(open);open.forceActiveFocus();return}
        let count=Object.keys(infoWindows).length
        let area=manager.primaryDisplayRect
        let window=infoFactory.createObject(desktop,{details:details,
            x:area.x+140+24*(count%8),y:area.y+60+24*(count%8)})
        infoWindows[details.key]=window
        window.closeRequested.connect(function(){
            delete desktop.infoWindows[details.key]
            window.destroy()
            manager.refocus()
        })
        window.raised.connect(function(){desktop.raiseInfo(window)})
        raiseInfo(window)
        window.forceActiveFocus()
    }
    function formatSize(bytes) {
        if(bytes<1024)return bytes+" bytes"
        if(bytes<1024*1024)return Math.max(1,Math.round(bytes/1024))+"K"
        if(bytes<1024*1024*1024)return (bytes/1024/1024).toFixed(1)+" MB"
        return (bytes/1024/1024/1024).toFixed(2)+" GB"
    }
    function confirmEmptyTrash() {
        if(manager.shellModal || desktopFiles.busy)return
        let summary=desktopFiles.trashSummary()
        if(summary.items===0){statusMessage="The Trash is empty.";return}
        emptyTrashDialog.message="The Trash contains "+summary.items+(summary.items===1?" item":" items")+". It uses "+
            (summary.complete?"":"at least ")+formatSize(summary.bytes)+" of disk space. "+
            "Are you sure you want to permanently remove "+(summary.items===1?"this item?":"these items?")
        emptyTrashDialog.open()
    }
    // The Application menu lists applications by name, as 9.2.2 does (checked in Lily Hewitt's 9.2.2 VM),
    // and Command-Tab / Command-Shift-Tab bring the next / previous one in that list forward at
    // once, wrapping, with no switcher palette.
    // In 9.2.2 control panels and desk accessories were applications of their own: open, each is
    // listed in the Application menu and the Application Switcher (Lily Hewitt, 2026-11-07: Control Panel
    // wasn't). Their ids are "shell:<action>"; choosing one brings that window forward.
    function openShellApplications() {
        const windows=[{name:"Control Panels",action:"control-panels-window",item:controlPanels},
                       {name:"Control Panel",action:"control-panel",item:classicControlPanel},
                       {name:"Asset Importer",action:"asset-importer",item:assetImporter},
                       {name:"Calculator",action:"calculator",item:calculator},
                       {name:"Software Update",action:"software-update",item:softwareUpdate},
                       {name:"Key Caps",action:"key-caps",item:keyCapsWindow},
                       {name:"Note Pad",action:"note-pad",item:notePadWindow},
                       {name:"Scrapbook",action:"scrapbook",item:scrapbookWindow},
                       {name:"Sherlock 2",action:"sherlock",item:sherlockWindow},
                       {name:"Apple System Profiler",action:"system-profiler",item:systemProfilerWindow},
                       {name:"Launcher",action:"launcher",item:launcherWindow}]
        return windows.filter(function(w){return w.item && w.item.visible}).map(function(w){
            const member=w.item.workspaceMember
            return {id:"shell:"+w.action,orderKey:"shell:"+w.action,name:w.name,icon:manager.applicationIcon("shell:"+w.action),hidden:false,attention:false,shell:true,
                    active:manager.desktopActive && Boolean(w.item.front),
                    screen:member && member.screen ? member.screen : manager.screenAt(Qt.rect(w.item.x,w.item.y,w.item.width,w.item.height)),
                    item:w.item,workspaces:member && member.workspace>0 ? [member.workspace] : [],onShownWorkspace:!member || !member.away}})
    }
    // Restart Desktop after an update (Software Update): the open applications and the desktop's own
    // windows close as at Log Out and open again in a new desktop, without Log In.
    function restartDesktop() {
        let windows=openShellApplications().map(function(w){return String(w.id).slice(6)})
        manager.restartDesktop(windows)
    }
    Connections {target:manager;function onReopenShellWindows(actions){
        for(const action of actions)desktop.dispatchShellCommand(action,0)
    }}
    function applicationsByName() { return applicationsFor("",contextFor("")) }
    function applicationsFor(output, context = contextFor(output)) {
        const scoped=multipleMenuBars && output
        const selected=scoped ? shellForOutput(output,context) : null
        const shell=openShellApplications().filter(function(w){return !scoped || w.screen===output})
            .map(function(w){return scoped ? Object.assign({},w,{active:w.item===selected}) : w})
        // Finder is active only while no built-in window is in front.
        // The password box's agent is listed only while its box is in front (manager.applications' agent).
        const apps=(scoped ? context.applications || [] : manager.applications).filter(function(a){return !a.agent || a.active}).map(function(a){
            return a.name==="Finder" && shell.some(function(w){return w.active}) ? Object.assign({},a,{active:false}) : a})
        return apps.concat(shell).sort(function(a,b){
            return String(a.name).localeCompare(String(b.name),undefined,{sensitivity:"base"}) || String(a.id).localeCompare(String(b.id))})
            .map(function(a){return Object.assign({},a,{label:workspaceLabel(a)})})
    }
    // "Steam (2)" (Lily Hewitt, 2026-11-14): an application says which workspaces its windows are on,
    // also the one showing (she asked again for every application, 2026-11-15). None open keeps the plain name.
    function workspaceLabel(application) {
        const numbers=application.workspaces||[]
        return numbers.length ? application.name+" ("+numbers.join(", ")+")" : application.name
    }
    function activateListedApplication(id,output = "") {
        if(String(id).startsWith("shell:")) {
            if(output && !applicationsFor(output).some(function(a){return a.id===id}))return
            if(id==="shell:launcher")launcherWindow.open()
            else dispatchShellCommand(String(id).slice(6),0)
        } else if(multipleMenuBars && output)manager.activateMonitorApplication(output,id)
        else manager.activateApplication(id)
    }
    function switchApplication(step) {
        const output=multipleMenuBars ? manager.focusedOutput() : ""
        let apps=applicationsFor(output)
        let current=apps.findIndex(function(a){return a.active})
        if(!apps.length || (apps.length===1 && (current===0 || !multipleMenuBars)))return
        let next=apps[(current<0 && multipleMenuBars ? (step>0 ? 0 : apps.length-1) : (Math.max(0,current)+step+apps.length)%apps.length)]
        closeMenu()
        activateListedApplication(next.id,output)
    }
    // Workspaces, as in Sway/i3 (Lily Hewitt, 2026-11-12; docs/modern-conveniences.md): Command-1…9
    // show one on the current screen, Command-Control-1…9 move the front window there, and
    // Alt-Tab / Alt-Shift-Tab go to the next / previous one that has windows. Command-Tab stays 9.2.2's.
    Instantiator {
        model: 9
        delegate: QtObject {
            id: slot
            required property int index
            readonly property Shortcut show: Shortcut {
                sequence:"Meta+"+(slot.index+1);autoRepeat:false;enabled:!manager.shellModal && !manager.nativeDragging
                onActivated:{desktop.closeMenu();manager.showWorkspace(slot.index+1)}
            }
            readonly property Shortcut move: Shortcut {
                sequences:["Meta+Ctrl+"+(slot.index+1)];autoRepeat:false
                enabled:!manager.shellModal && !manager.nativeDragging
                onActivated:{desktop.closeMenu();desktop.moveFrontWindowToWorkspace(slot.index+1)}
            }
        }
    }
    Shortcut {sequence:"Alt+Tab";enabled:!manager.shellModal && !manager.nativeDragging
              onActivated:{desktop.closeMenu();manager.cycleWorkspace(1,desktop.shellWorkspaceWindows())}}
    Shortcut {sequences:["Alt+Shift+Tab","Alt+Shift+Backtab","Alt+Backtab"];enabled:!manager.shellModal && !manager.nativeDragging
              onActivated:{desktop.closeMenu();manager.cycleWorkspace(-1,desktop.shellWorkspaceWindows())}
              onActivatedAmbiguously:activated()}
    Shortcut {sequence:"Meta+Tab";enabled:!manager.shellModal && !manager.nativeDragging;onActivated:desktop.switchApplication(1)}
    // Several spellings: a real keyboard's layout makes more than one match (see the screenshot keys).
    Shortcut {sequences:["Meta+Shift+Tab","Meta+Shift+Backtab","Meta+Backtab"];enabled:!manager.shellModal && !manager.nativeDragging
              onActivated:desktop.switchApplication(-1);onActivatedAmbiguously:activated()}
    // The keyboard menu, as 9.2.2's: in the menu bar while more than one Keyboard Layout is
    // checked (Keyboard control panel), listing them with the one in use checked; Command-Option-
    // Space moves to the next. It is the menu after the Application menu (keyboardMenuIndex).
    readonly property int keyboardMenuIndex:barEntries.length+1
    readonly property var keyboardLayouts:manager.input.keyboard.layouts
    readonly property bool keyboardMenuShown:keyboardLayouts.length>1
    // The menu's title: no flags here, the layout's short name ("DE", "CH-FR").
    function keyboardShortName(id) {
        const named={"ca(multix)":"CSA","us(dvorak)":"DV","us(intl)":"US-INTL","ch(fr)":"CH-FR"}
        return named[id] || String(id).toUpperCase()
    }
    function nextKeyboardLayout() {
        const layouts=keyboardLayouts
        if(layouts.length<2)return
        manager.input.set("keyboard","layout",layouts[(layouts.indexOf(manager.input.keyboard.layout)+1)%layouts.length])
    }
    Shortcut {sequences:["Meta+Alt+Space"];enabled:desktop.keyboardMenuShown && !manager.shellModal;onActivated:desktop.nextKeyboardLayout();onActivatedAmbiguously:activated()}
    // Shell menus in the 9.2.2 Finder layout (docs/historical-fidelity-review.md F07/F08).
    // Each menu command's key comes from manager.menuShortcuts (9.2.2's or the user's, Keyboard ▸
    // Menu Shortcuts…): an entry names its command, and the key it shows is that command's.
    function shellMenuEntries(index) {
        const kind=index>=0 && index<barEntries.length ? barEntries[index].kind : ""
        const entries=rawShellMenuEntries(index)
        return withMenuKeys(simpleFinder ? simpleMenu(kind,entries) : entries, manager.menuShortcuts.revision)
    }
    // Preferences ▸ Simple Finder: "only the essential features and commands" (Lily Hewitt's VM,
    // 2026-12-31), the menus 9.2.2 left and none of their keys. Lock Screen and Log Out stay below Special's line.
    readonly property bool simpleFinder:manager.finderPreferences.simpleFinder
    readonly property var simpleMenus:({
        "desktop-file":["file.new-folder","file.open","file.close-window","-","file.duplicate","-","file.find","file.search-internet"],
        "desktop-edit":["edit.cut","edit.copy","edit.paste","-","edit.preferences"],
        "desktop-view":["view.as-icons","view.as-buttons","view.as-list"],
        "special":["special.empty-trash","-","special.eject","-","special.shut-down","-","lock-screen","special.log-out"]})
    function simpleMenu(kind, entries) {
        const kept=simpleMenus[kind]
        if(!kept)return entries
        let shown=[]
        for(const id of kept){
            if(id==="-"){if(shown.length && !shown[shown.length-1].separator)shown.push({separator:true,action:"separator"});continue}
            const entry=entries.find(function(e){return e && (e.command===id || (!e.command && e.action===id))})
            if(entry)shown.push(entry)
        }
        while(shown.length && shown[shown.length-1].separator)shown.pop()
        return shown
    }
    function withMenuKeys(entries, revision) {
        return entries.map(function(entry){
            if(!entry || (!entry.command && !entry.children))return entry
            let shown=Object.assign({},entry)
            if(entry.command)shown.key=simpleFinder ? "" : manager.menuShortcuts.label(entry.command)
            if(entry.children)shown.children=withMenuKeys(entry.children,revision)
            return shown
        })
    }
    // The bar's root that holds a command now (-1: none, e.g. an application's own menus are up).
    function commandRoot(command) {
        const section=command.slice(0,command.indexOf("."))
        const kinds=command==="file.close-window" ? ["desktop-file","app-file"] : section==="file" ? ["desktop-file"]
            : section==="edit" ? ["desktop-edit"] : section==="view" ? ["desktop-view"] : section==="special" ? ["special"]
            : section==="help" ? ["help"] : []
        return barEntries.findIndex(function(m){return kinds.includes(m.kind)})
    }
    function findMenuCommand(entries, command) {
        for(let entry of entries){
            if(!entry || entry.separator)continue
            if(entry.command===command)return entry
            if(entry.children && entry.enabled!==false){let found=findMenuCommand(entry.children,command);if(found)return found}
        }
        return null
    }
    // Whether a command's key does anything now: its item is in a menu and can be chosen. The desktop's
    // own File, Edit and View commands act on its icons, so typing keeps them: a sticky note keeps
    // Command-N for a new note, a name field its Command-C.
    function commandAvailable(command) {
        const root=commandRoot(command)
        if(root<0 || simpleFinder)return false
        const typing=desktop.Window.activeFocusItem && desktop.Window.activeFocusItem.cursorPosition!==undefined
        if(typing && ["desktop-file","desktop-edit","desktop-view"].includes(barEntries[root].kind))
            return false
        const entry=findMenuCommand(rawShellMenuEntries(root),command)
        return Boolean(entry) && entry.enabled!==false && entry.action!=="none"
    }
    // A command's key runs its menu item when that item is in a menu now and can be chosen.
    function runMenuCommand(command) {
        const root=commandRoot(command)
        if(root<0)return
        const entry=findMenuCommand(rawShellMenuEntries(root),command)
        if(entry && entry.enabled!==false && entry.action!=="none")dispatchShellCommand(entry.action,entry.id)
    }
    // Control as well as Command (a nested session's host keeps Super); a shifted symbol has several
    // spellings (Command-? is also Command-Shift-/), see the screenshot keys below.
    function shortcutSequences(sequence) {
        if(!sequence)return []
        let list=[sequence]
        if(sequence.indexOf("Meta+")>=0 && sequence.indexOf("Ctrl+")<0)list.push(sequence.replace("Meta+","Ctrl+"))
        if(sequence.endsWith("+?"))list=list.concat(list.map(function(s){return s.slice(0,-1)+"Shift+?"}),
                                                    list.map(function(s){return s.slice(0,-1)+"Shift+/"}))
        return list
    }
    function rawShellMenuEntries(index) {
        if(index===keyboardMenuIndex)return keyboardLayouts.map(function(id){
            return {text:manager.input.layoutName(id),name:"keyboard-layout-"+id,action:"keyboard-layout",id:id,checked:id===manager.input.keyboard.layout}})
        if(index===barEntries.length) {
            // Open On Display (Rocky, ported in update 57): the monitor this application opens on.
            const windowId=menuContext.window
            const displays=windowId ? manager.launchDisplayOptions(windowId) : []
            let commands=[
                {text:"Hide "+(applicationsFor(menuOutput,menuContext).find(function(a){return a.active})?.name || "Finder"),action:"hide",enabled:manager.applications.some(function(a){return !a.active && !a.hidden})},
                {text:"Hide Others",action:"hide-others",enabled:manager.applications.some(function(a){return !a.active && !a.hidden})},
                {text:"Show All",action:"show-all",enabled:manager.applications.some(function(a){return a.hidden})}]
            if(displays.length)commands.push({
                text:"Open On Display",action:"launch-display-menu",
                children:displays.map(function(display){
                    return {text:display.label,action:"launch-display",name:"launch-display-"+(display.name||"default"),
                            id:{window:windowId,output:display.name},bullet:display.selected,enabled:display.enabled}
                })})
            return commands.concat([{separator:true,action:"separator"}],desktop.applicationsFor(menuOutput,menuContext).map(function(a){return {text:a.label,plainText:a.name,action:"app",id:a.id,icon:a.icon,checked:a.active,marked:a.attention && !a.active,glyph:a.name==="Finder"?"disk":"application"}}))
        }
        if(index===0){
            // Every item but About This Computer has its icon, as in 9.2.2: applications their own,
            // folders a folder, each control panel its own (imported when there is one).
            const icon=function(name){return manager.applicationIcon("shell:"+name)}
            const panel=function(text,action){return {text:text,action:action,glyph:"control-panel",icon:icon(action)}}
            // Apple Menu Options: folders without submenus open as themselves (Control Panels its window,
            // Recent Applications the Applications browser); remembering recent items can be off.
            const options=desktop.appearance.appleMenu||({})
            const submenus=options.submenus!==false
            let recent=manager.recentApplications.slice(0,options.recentApplications||10)
                .map(function(a){return {text:a.name,action:"launch",id:a.id,glyph:"application",icon:manager.applicationIcon(a.id)}})
            let documents=manager.recentDocuments.slice(0,options.recentDocuments||10)
                .map(function(d){return {text:d.name,action:"open-recent-document",id:d.target,enabled:d.exists,glyph:"document"}})
            if(documents.length)documents=documents.concat([{separator:true,action:"separator"},{text:"Clear Menu",action:"clear-recent-documents"}])
            const folder=function(item,action,children){return submenus?Object.assign(item,{children:children}):Object.assign(item,{action:action})}
            return [
                {text:"About This Computer",action:"about"},
                {separator:true,action:"separator"},
                {text:"App Store",action:"app-store",glyph:"application",icon:icon("app-store")},
                {text:"Apple System Profiler",action:"system-profiler",glyph:"application",icon:icon("system-profiler")},
                {text:"Applications…",action:"applications",glyph:"folder",icon:icon("folder")},
                {text:"Asset Importer",action:"asset-importer",glyph:"application",icon:icon("asset-importer")},
                {text:"Calculator",action:"calculator",glyph:"application",icon:icon("calculator")},
                {text:"Control Panel",action:"control-panel",glyph:"application",icon:icon("control-panel")},
                folder({text:"Control Panels",action:"control-panels",glyph:"folder",icon:icon("folder")},"control-panels-window",[
                    {text:"All Control Panels…",action:"control-panels-window",glyph:"control-panel",icon:icon("control-panels-window")},
                    {separator:true,action:"separator"},
                    panel("Appearance…","appearance"),
                    panel("Apple Menu Options…","apple-menu-options"),
                    panel("Bluetooth…","bluetooth"),
                    panel("Control Strip…","control-strip-panel"),
                    panel("Date & Time…","date-time"),
                    panel("Desktop Picture…","desktop-picture"),
                    panel("Energy Saver…","energy"),
                    panel("Extensions Manager…","extensions-manager"),
                    panel("File Exchange…","file-exchange"),
                    panel("Fingerprints…","fingerprints"),
                    panel("Keyboard…","keyboard"),
                    {text:"Launcher",action:"launcher",glyph:"control-panel",icon:icon("launcher")},
                    panel("Location Manager…","location-manager"),
                    panel("Memory…","memory"),
                    panel("Monitors…","monitors"),
                    panel("Mouse & Trackpad…","mouse"),
                    panel("Network…","network"),
                    panel("Numbers…","numbers"),
                    panel("Quick Controls…","quick-controls"),
                    panel("Software Update…","software-update"),
                    panel("Sound…","sound"),
                    panel("Speech…","speech"),
                    panel("Startup Disk…","startup-disk"),
                    panel("Text…","text")]),
                // Favorites, as 9.2.2's: the items added with File ▸ Add To Favorites (choosing the folder
                // itself, with submenus off, opens the Favorites folder, where they can be removed).
                folder({text:"Favorites",action:"favorites",glyph:"folder",icon:icon("folder")},"favorites-folder",
                    manager.favorites().length ? manager.favorites().map(function(f){
                        return {text:f.name,action:"open-favorite",id:f.target,enabled:f.exists,glyph:f.folder?"folder":"document",
                                icon:f.folder?icon("folder"):""}})
                    : [{text:"No Favorites",action:"none",enabled:false}]),
                {text:"Key Caps",action:"key-caps",glyph:"application",icon:icon("key-caps")},
                {text:"Note Pad",action:"note-pad",glyph:"application",icon:icon("note-pad")},
                {text:"Puzzle",action:"puzzle",glyph:"application",icon:icon("puzzle")},
                {text:"Scrapbook",action:"scrapbook",glyph:"application",icon:icon("scrapbook")},
                {text:"Sherlock 2",action:"sherlock",glyph:"application",icon:icon("sherlock")},
                {text:"Snapshot",action:"snapshot",glyph:"application",icon:icon("snapshot")},
                {text:"Stickies",action:"sticky-notes",glyph:"application",icon:icon("sticky-notes"),children:[
                    {text:"New Note",action:"sticky-new"},
                    {separator:true,action:"separator"},
                    {text:manager.stickies.hidden?"Show All Notes":"Hide All Notes",action:"sticky-toggle",enabled:manager.stickies.count>0}]},
                ].concat(options.rememberRecent===false?[]:[
                    folder({text:"Recent Applications",action:"recent-applications",glyph:"folder",icon:icon("folder")},"applications",
                           recent.length?recent:[{text:"No Recent Applications",action:"none",enabled:false}]),
                    folder({text:"Recent Documents",action:"recent-documents",glyph:"folder",icon:icon("folder")},"recent-documents-folder",
                           documents.length?documents:[{text:"No Recent Documents",action:"none",enabled:false}])])
                .concat([{text:"Terminal",action:"terminal",glyph:"application",icon:icon("terminal")}])
        }
        let kind=barEntries[index]?barEntries[index].kind:""
        let ready=!desktopFiles.busy
        if(kind==="app-file")return [{text:"Close Window",command:"file.close-window",action:"close-active-window",name:"file-close-window",
            id:manager.desktopActive ? currentShellWindow() : manager.activeWindowId,
            enabled:manager.desktopActive ? canCloseShellWindow() : manager.canCloseActiveWindow}]
            // With the Launcher in front: the Applications window, whose Add To Launcher adds one (Lily
            // Hewitt, 2026-11-16: no way to add from here), and its items' folder, to rearrange or remove them.
            .concat(manager.desktopActive && launcherWindow.visible && launcherWindow.front
                    ? [{separator:true,action:"separator"},{text:"Add Application…",action:"applications",name:"file-launcher-add-application"},
                       {text:"Open Launcher Items",action:"launcher-items",name:"file-launcher-items"}] : [])
        if(kind==="sherlock-find")return [
            {text:"Find Files",key:"⌘F",action:"sherlock-files",name:"sherlock-find-files"},
            {text:"Find by Content",key:"⌘G",action:"sherlock-contents",name:"sherlock-find-contents"}]
        // The 9.2.2 Finder's File menu with the desktop in front (Lily Hewitt's VM, 2026-12-31), in its order,
        // names and keys; this desktop's own commands follow, after a line (Lily Hewitt: keep them).
        const printing=manager.printing && manager.printing.available
        if(kind==="desktop-file")return [
            {text:"New Folder",command:"file.new-folder",action:"new-folder",enabled:ready},
            {text:"Open",command:"file.open",action:"selection",enabled:desktopFiles.selectionCount>0 && ready},
            {text:"Print",command:"file.print",action:"print",name:"file-print",enabled:printing && desktopFiles.selectedDocument!=="" && ready},
            {text:"Move To Trash",command:"file.move-to-trash",action:"trash",enabled:desktopFiles.canModifySelection && ready},
            {text:"Close Window",command:"file.close-window",action:"close-active-window",enabled:false},
            {separator:true,action:"separator"},
            // The Get Info window has only General Information here (no file sharing or application memory).
            {text:"Get Info",action:"get-info-menu",name:"file-get-info",enabled:desktopFiles.selectionCount===1,children:[
                {text:"General Information",command:"file.get-info",action:"get-info",name:"get-info-general"},
                {text:"Sharing…",action:"none",enabled:false},
                {text:"Memory",action:"none",enabled:false}]},
            {text:"Label",action:"label-menu",enabled:desktopFiles.canModifySelection && ready,children:desktop.labelEntries()},
            {text:"Duplicate",command:"file.duplicate",action:"duplicate",enabled:desktopFiles.canModifySelection && ready},
            {text:"Make Alias",command:"file.make-alias",action:"make-alias",name:"file-make-alias",enabled:desktopFiles.canModifySelection && ready},
            {text:"Add To Favorites",command:"file.add-to-favorites",action:"add-to-favorites",name:"file-add-favorites",enabled:desktopFiles.selectionCount>0 && ready},
            // Put Away with a disk selected ejects it, as the 9.2.2 Finder does.
            {text:"Put Away",command:"file.put-away",action:"eject",name:"file-put-away",enabled:desktopFiles.selectedDrive!=="" && manager.removableMedia.canEject(desktopFiles.selectedDrive)},
            {text:"Encrypt",command:"file.encrypt",action:"encrypt",name:"file-encrypt",enabled:false},
            {separator:true,action:"separator"},
            {text:"Find…",command:"file.find",action:"sherlock",name:"file-find"},
            {text:"Search Internet…",command:"file.search-internet",action:"search-internet",name:"file-search-internet"},
            {text:"Show Original",command:"file.show-original",action:"show-original",name:"file-show-original",enabled:desktopFiles.selectedAliasTarget!==""},
            {separator:true,action:"separator"},
            {text:"Page Setup…",command:"file.page-setup",action:"page-setup",name:"file-page-setup",enabled:printing},
            {text:"Print Desktop…",command:"file.print-window",action:"print-desktop",name:"file-print-desktop",enabled:printing},
            {separator:true,action:"separator"},
            {text:"Open With…",command:"file.open-with",action:"open-with",enabled:desktopFiles.selectedDocument!=="" && ready},
            {text:"Rename…",command:"file.rename",action:"rename",enabled:Boolean(desktopFiles.renameTarget.key) && ready},
            {text:"Add To Launcher",command:"file.add-to-launcher",action:"add-to-launcher",name:"file-add-launcher",enabled:desktopFiles.selectionCount>0 && ready},
            {text:"Open Desktop Folder",action:"desktop-folder"}]
        // Edit as in the 9.2.2 Finder (checked in Lily Hewitt's 9.2.2 VM): no separator before Show Clipboard.
        // Copy with icons selected copies their names as text, one per line, as the Finder does.
        // For an application without menus of its own, each command is that application's shortcut,
        // sent as Command and the key shown (command_keys.hpp); Clear sends Delete.
        // A desk accessory in front that has edit commands (Scrapbook) takes Cut, Copy, Paste and Clear.
        let accessory=desktop.editAccessory()
        if(kind==="desktop-edit" && accessory)return [
            {text:"Undo",command:"edit.undo",action:"none",enabled:false},
            {separator:true,action:"separator"},
            {text:"Cut",command:"edit.cut",action:"accessory-edit",id:"cut",name:"edit-cut",enabled:accessory.editCommands.cut===true},
            {text:"Copy",command:"edit.copy",action:"accessory-edit",id:"copy",name:"edit-copy",enabled:accessory.editCommands.copy===true},
            {text:"Paste",command:"edit.paste",action:"accessory-edit",id:"paste",name:"edit-paste",enabled:accessory.editCommands.paste===true},
            {text:"Clear",command:"edit.clear",action:"accessory-edit",id:"clear",name:"edit-clear",enabled:accessory.editCommands.clear===true},
            {text:"Select All",command:"edit.select-all",action:"none",enabled:false},
            {text:"Show Clipboard",command:"edit.show-clipboard",action:"show-clipboard",name:"show-clipboard",enabled:Boolean(manager.clipboard)},
            {separator:true,action:"separator"},
            {text:"Preferences…",command:"edit.preferences",action:"finder-preferences",name:"edit-preferences"}]
        if(kind==="desktop-edit")return [
            {text:"Undo",command:"edit.undo",action:"none",enabled:false},
            {separator:true,action:"separator"},
            {text:"Cut",command:"edit.cut",action:"none",enabled:false},
            {text:"Copy",command:"edit.copy",action:"copy-names",name:"edit-copy",enabled:desktopFiles.selectionCount>0 && Boolean(manager.clipboard)},
            {text:"Paste",command:"edit.paste",action:"none",enabled:false},
            {text:"Clear",action:"none",enabled:false},
            {text:"Select All",command:"edit.select-all",action:"select-all",name:"edit-select-all"},
            {text:"Show Clipboard",command:"edit.show-clipboard",action:"show-clipboard",name:"show-clipboard",enabled:Boolean(manager.clipboard)},
            {separator:true,action:"separator"},
            {text:"Preferences…",command:"edit.preferences",action:"finder-preferences",name:"edit-preferences"}]
        if(kind==="app-edit")return [
            {text:"Undo",key:"⌘Z",action:"edit",id:44,name:"edit-undo"},
            {separator:true,action:"separator"},
            {text:"Cut",key:"⌘X",action:"edit",id:45,name:"edit-cut"},
            {text:"Copy",key:"⌘C",action:"edit",id:46,name:"edit-copy"},
            {text:"Paste",key:"⌘V",action:"edit",id:47,name:"edit-paste"},
            {text:"Clear",action:"edit",id:-111,name:"edit-clear"},
            {text:"Select All",key:"⌘A",action:"edit",id:30,name:"edit-select-all"},
            {text:"Show Clipboard",action:"show-clipboard",name:"show-clipboard",enabled:Boolean(manager.clipboard)}]
        // The 9.2.2 Finder's View menu with the desktop in front: the desktop is icons or buttons, never a
        // list or a window, and has no columns.
        if(kind==="desktop-view")return [
            {text:"as Icons",command:"view.as-icons",action:"view-as",id:"icons",name:"view-as-icons",checked:!manager.finderPreferences.desktopButtons},
            {text:"as Buttons",command:"view.as-buttons",action:"view-as",id:"buttons",name:"view-as-buttons",checked:manager.finderPreferences.desktopButtons},
            {text:"as List",command:"view.as-list",action:"none",enabled:false},
            {separator:true,action:"separator"},
            {text:"as Window",action:"none",enabled:false},
            {text:"as Pop-up Window",action:"none",enabled:false},
            {separator:true,action:"separator"},
            {text:"Clean Up",command:"view.clean-up",action:"clean-up"},
            {text:"Arrange",action:"arrange-menu",name:"view-arrange",enabled:ready,children:[
                {text:"by Name",action:"arrange",id:"name",name:"arrange-name"},
                {text:"by Date Modified",action:"arrange",id:"modified",name:"arrange-modified"},
                {text:"by Date Created",action:"arrange",id:"created",name:"arrange-created"},
                {text:"by Size",action:"arrange",id:"size",name:"arrange-size"},
                {text:"by Kind",action:"arrange",id:"kind",name:"arrange-kind"},
                {text:"by Label",action:"arrange",id:"label",name:"arrange-label"}]},
            {text:"Reset Column Positions",action:"none",enabled:false},
            {separator:true,action:"separator"},
            {text:"View Options…",command:"view.view-options",action:"view-options",name:"view-options",enabled:ready}]
        if(kind==="window"){
            let windows=manager.windowMenu().filter(function(w){return !menuOutput || w.output===menuOutput})
                .map(function(w){return {text:w.title,action:"window",id:w.id,checked:w.active}})
            // 9.2.2's Window menu starts with the Desktop, ticked while it is in front.
            return [{text:"Desktop",action:"activate-desktop",name:"window-desktop",checked:manager.desktopActive && !windows.some(function(w){return w.active})},
                    {separator:true,action:"separator"}].concat(windows)
        }
        // The 9.2.2 Finder's Special menu (Lily Hewitt's VM, 2026-12-31); Sleep, Restart and Shut Down only in a
        // whole session. This desktop's own commands follow after a line: Lock Screen and Log Out, then Game Mode.
        if(kind==="special")return [
            {text:"Empty Trash…",command:"special.empty-trash",action:"empty-trash",name:"empty-trash",enabled:ready},
            {separator:true,action:"separator"},
            {text:"Eject",command:"special.eject",action:"eject",enabled:desktopFiles.selectedDrive!=="" && manager.removableMedia.canEject(desktopFiles.selectedDrive)},
            {text:"Burn CD…",action:"none",name:"burn-cd",enabled:false},
            {text:"Erase Disk…",command:"special.erase-disk",action:"erase-disk",name:"erase-disk",
             enabled:desktopFiles.selectedDrive!=="" && manager.eraseDisk.available && !manager.eraseDisk.erasing}].concat(manager.powerAvailable ? [
            {separator:true,action:"separator"},
            {text:"Sleep",command:"special.sleep",action:"sleep"},
            {text:"Restart",command:"special.restart",action:"restart"},
            {text:"Shut Down",command:"special.shut-down",action:"shut-down"}] : []).concat([
            {separator:true,action:"separator"}]).concat(manager.powerAvailable ? [
            // Not in 9.2.2 (Lily Hewitt, 2026-11-11): lock before walking away; Control-Option-L (the
            // session's own key, so it isn't in the shortcut table).
            {text:"Lock Screen",key:"⌃⌥L",action:"lock-screen",name:"lock-screen"}] : []).concat([
            {text:"Log Out",command:"special.log-out",action:"quit"}]).concat(manager.gameModeAvailable ? [
            // Not in 9.2.2 (Lily Hewitt, 2026-12-26 and 12-30): every game in a Platinum library on its own
            // screen (docs/game-mode.md); a game Game Mode can't find by itself is added in GameModeWindow.qml.
            {separator:true,action:"separator"},
            {text:"Game Mode",action:"game-mode",name:"game-mode"},
            {text:"Add a Game to Game Mode…",action:"game-mode-add",name:"game-mode-add"}] : [])
        // The 9.2.2 Finder's Help menu; About Platinum Reality is this desktop's own.
        return [{text:"Help Center",command:"help.help-center",action:"help",name:"help-center"},
            {text:manager.finderPreferences.balloons ? "Hide Balloons" : "Show Balloons",command:"help.show-balloons",action:"show-balloons",name:"show-balloons"},
            {separator:true,action:"separator"},
            {text:"Mac Help",command:"help.mac-help",action:"help",name:"mac-help"},
            {separator:true,action:"separator"},
            {text:"About Platinum Reality…",action:"about"}]
    }
    // A strip menu lays itself out under the still pointer as it appears; the row that passes under
    // it isn't being pointed at. Until the pointer has had a moment, entering a row opens no submenu
    // (every Handheld menu capture showed Charge Limit's open by itself, and a click there was lost).
    property real stripMenuOpenedAt:0
    function openStripModule(module, anchor) {
        if(manager.shellModal)return
        if(stripModule===module){closeMenu();return}
        closeMenu(false);manager.beginMenu()
        stripAnchor=anchor.mapToItem(desktop,0,0,anchor.width,anchor.height)
        stripMenuOpenedAt=Date.now()
        stripModule=module
        if(["monitors","wifi"].includes(module))quickControls.service.refresh()
        if(module==="soundsource" && soundPanel.service)soundPanel.service.refresh()
        if(module==="printer" && manager.printers)manager.printers.refresh()
        if(module==="keychain" && manager.keychains)manager.keychains.refresh()
        if(module==="camera")manager.camera.refresh()
        if(module==="handheld")manager.handheld.refresh()
        // Opening the Wi-Fi module looks for networks, as later AirPort menus do.
        if(module==="wifi")wifiAlert.service.scan()
        else if(module==="battery" && manager.battery)manager.battery.refresh()
        else if(module.startsWith("status:"))manager.statusItems.prepare(module.slice(7))
    }
    // Hardware volume, mute and brightness keys step the same controls as the Control Strip,
    // through the Quick Controls service (which tests replace with a fake helper).
    property var pendingLevel: null
    function adjustLevel(control, delta, retried = false) {
        let service=quickControls.service
        let item=(service.state||({}))[control==="mute"?"volume":control]
        if(!item) {
            // Levels are not known yet: read them once, then apply this key press.
            if(!retried){pendingLevel={control:control,delta:delta};service.refresh()}
            return
        }
        if(!item.available)return
        // Read before changing: QML sees the service's live state, so set() alters item.
        const muted=Boolean(item.muted), current=Math.round(item.value)
        if(control==="mute") {
            service.set("mute",muted?0:1)
            showLevel("volume",current,!muted)
            return
        }
        let value=Math.max(control==="brightness"?5:0,Math.min(100,current+delta))
        if(control==="volume" && muted)service.set("mute",0)
        service.set(control,value)
        showLevel(control,value,false)
    }
    function showLevel(control, value, muted) {
        levelIndicator.control=control;levelIndicator.value=value;levelIndicator.muted=muted
        levelIndicator.visible=true;levelTimer.restart()
    }
    Connections {
        target:quickControls.service
        function onStateChanged() {
            let pending=desktop.pendingLevel
            if(!pending)return
            desktop.pendingLevel=null
            desktop.adjustLevel(pending.control,pending.delta,true)
        }
    }
    Shortcut {sequence:"Volume Up";onActivated:desktop.adjustLevel("volume",5)}
    Shortcut {sequence:"Volume Down";onActivated:desktop.adjustLevel("volume",-5)}
    Shortcut {sequence:"Volume Mute";autoRepeat:false;onActivated:desktop.adjustLevel("mute",0)}
    Shortcut {sequence:"Monitor Brightness Up";onActivated:desktop.adjustLevel("brightness",5)}
    Shortcut {sequence:"Monitor Brightness Down";onActivated:desktop.adjustLevel("brightness",-5)}
    // DBusMenu labels mark mnemonics with "_" ("__" is a literal underscore).
    function plainLabel(label) {
        return String(label).replace(/__/g,"\u0001").replace(/_/g,"").replace(/\u0001/g,"_")
    }
    // A tray item's menu (docs/tray-and-notifications.md): "Open <Title>" first, as strip modules
    // open their owner, then the application's own entries. Submenus are shown flattened under
    // a disabled heading, since strip menus do not cascade.
    function statusMenuEntries(key) {
        let items=manager.statusItems ? manager.statusItems.items : []
        let revision=manager.statusItems.menuRevision
        let item=items.find(function(i){return i.key===key})
        if(!item)return []
        let entries=item.itemIsMenu ? [] : [{text:"Open "+item.title,action:"status-activate",id:key,name:"status-open"}]
        let flatten=function(list,depth){
            for(let entry of list){
                if(entry.visible===false)continue
                if(entry.separator){entries.push({separator:true,action:"separator"});continue}
                let label=plainLabel(entry.label)
                let children=entry.children||[]
                entries.push({text:"   ".repeat(depth)+label,action:children.length?"none":"status-invoke",id:key+"#"+entry.id,
                              enabled:entry.enabled!==false && children.length===0,checked:Boolean(entry.checkable && entry.checked),
                              name:"status-item-"+label})
                flatten(children,depth+1)
            }
        }
        let menu=manager.statusItems.menu(key)
        if(entries.length && menu.length && !menu[0].separator)entries.push({separator:true,action:"separator"})
        flatten(menu,0)
        return entries.length?entries:[{text:"No Menu",action:"none",enabled:false,name:"status-empty"}]
    }
    // Mac OS 9 strip modules are pop-up menus whose first item opens the owning control panel
    // (V922 E12); the quick settings follow the AirPort and Sound modules' forms.
    function stripMenuEntries(module) {
        if(module.startsWith("status:"))return statusMenuEntries(module.slice(7))
        let values=quickControls.values||({})
        let open=[{text:"Open Quick Controls…",action:"quick-controls"},{separator:true,action:"separator"}]
        let nearest=function(levels,value){return levels.reduce(function(a,b){return Math.abs(b-value)<Math.abs(a-value)?b:a})}
        let unavailable=function(label){return {text:quickControls.service.busy?"Checking…":label+" Unavailable",action:"none",name:"status",enabled:false}}
        if(module==="applications") {
            let recent=manager.recentApplications.map(function(a){return {text:a.name,action:"launch",id:a.id,glyph:"application"}})
            return [{text:"Open Applications…",action:"applications"},{separator:true,action:"separator"},
                    {text:"Finder",action:"finder",glyph:"disk",checked:manager.activeApplication==="Finder"}]
                .concat(recent.length?[{separator:true,action:"separator"}].concat(recent):[])
        }
        if(module==="appearance")return [{text:"Open Appearance…",action:"appearance"},{separator:true,action:"separator"},
            {text:"Desktop Picture…",action:"desktop-picture"},{text:"Hide Control Strip",action:"control-strip"}]
        // Energy Settings, as 9.2.2's: its control panel, a line, then Sleep Now. (9.2.2's Spin Down
        // Hard Disk has no honest equivalent for today's disks, so it is left out.)
        if(module==="energy")return [{text:"Open Energy Saver Control Panel",action:"energy"},{separator:true,action:"separator"},
            {text:"Sleep Now",action:"sleep",name:"sleep-now",enabled:manager.powerAvailable}]
        // SoundSource, as 9.2.2's: its control panel, then where sound plays; choosing one moves it there.
        if(module==="soundsource") {
            let audio=soundPanel.service, state=audio?audio.state||({}):({})
            open=[{text:"Open Sound Control Panel",action:"sound"},{separator:true,action:"separator"}]
            let outputs=state.outputs||[]
            if(!outputs.length)return open.concat([{text:audio&&audio.busy?"Checking…":"No Sound Outputs",action:"none",name:"status",enabled:false}])
            return open.concat(outputs.map(function(o){return {text:o.description,action:"sound-output",id:o.name,
                                                                  name:"sound-output-"+o.name,checked:o.name===state.defaultOutput}}))
        }
        if(module==="monitors") {
            let brightness=values.brightness||({})
            if(!brightness.available)return open.concat([unavailable("Brightness")])
            let level=nearest([10,25,50,75,100],brightness.value)
            return open.concat([10,25,50,75,100].map(function(l){return {text:"Brightness "+l+"%",action:"set-brightness",id:l,name:"brightness-"+l,checked:l===level}}))
        }
        if(module==="resolution")return resolutionMenuEntries()
        if(module==="workspaces")return workspaceMenuEntries()
        // Printer Selector, as 9.2.2's: the desktop printers, the default checked; choosing one makes
        // it the default. With none, its own "No Desktop Printers".
        // Keychain, as 9.2.2's Keychain Strip: Lock or Unlock each keychain by name, then Lock All
        // Keychains. Unlocking asks in the password store's own window. (9.2.2's Open Keychain
        // Access has no counterpart unless a keychain application is installed, so it is left out.)
        if(module==="keychain") {
            let service=manager.keychains, list=service?service.keychains:[]
            if(!list.length)return [{text:service&&service.available?"No Keychains":"Keychain Unavailable",
                                     action:"none",name:"keychain-none",enabled:false}]
            return list.map(function(k){return {text:k.locked?"Unlock “"+k.label+"”…":"Lock “"+k.label+"”",
                                                 action:k.locked?"keychain-unlock":"keychain-lock",id:k.path,
                                                 name:"keychain-"+k.label}})
                .concat([{separator:true,action:"separator"},
                         {text:"Lock All Keychains",action:"keychain-lock-all",name:"keychain-lock-all",
                          enabled:list.some(function(k){return !k.locked})}])
        }
        if(module==="printer") {
            let printers=manager.printers?manager.printers.printers:[]
            if(!printers.length)return [{text:manager.printers&&manager.printers.busy?"Checking…":"No Desktop Printers",
                                         action:"none",name:"printer-none",enabled:false}]
            return printers.map(function(p){return {text:p.name,action:"default-printer",id:p.name,name:"printer-"+p.name,
                                                     checked:p.default,enabled:!manager.printers.busy}})
        }
        if(module==="camera")return cameraMenuEntries()
        if(module==="clipboard")return clipboardMenuEntries()
        if(module==="bluetooth")return bluetoothMenuEntries()
        if(module==="battery")return batteryMenuEntries()
        if(module==="handheld")return handheldMenuEntries()
        let radio=values.wifi||({})
        open=[{text:"Open Network…",action:"network"},{separator:true,action:"separator"}]
        if(!radio.available)return open.concat([unavailable("Wi-Fi")])
        let entries=open.concat([{text:"Wi-Fi: "+(radio.enabled?"On":"Off"),action:"none",name:"status",enabled:false},
                                 {text:(radio.enabled?"Turn Wi-Fi Off":"Turn Wi-Fi On"),action:"set-wifi",id:radio.enabled?0:1,name:"wifi"}])
        return radio.enabled?entries.concat(wifiMenuEntries()):entries
    }
    // Clipboard (Lily Hewitt, 2026-11-12: "copy multiple things and be able to switch between them"):
    // the recent clippings, newest first, the clipboard's own checked; choosing one makes it the
    // clipboard again. Then Show Clipboard, and Clear Clipboard History (the clipboard itself stays).
    function clipboardMenuEntries() {
        let clipboard=manager.clipboard, list=clipboard?clipboard.history:[]
        let entries=list.length?list.map(function(c,i){return {text:c.label,action:"clipping",id:i,name:"clipping-"+i,
                                                               checked:c.current,glyph:c.kind==="picture"?"application":undefined,
                                                               icon:c.kind==="picture"?c.thumbnail:undefined}})
                               :[{text:"No Clippings",action:"none",name:"clipping-none",enabled:false}]
        return entries.concat([{separator:true,action:"separator"},
                               {text:"Show Clipboard",action:"show-clipboard",name:"clipboard-show",enabled:Boolean(clipboard)},
                               {text:"Clear Clipboard History",action:"clear-clippings",name:"clipboard-clear",
                                enabled:list.length>1 || (list.length===1 && !list[0].current)}])
    }
    // Camera (Lily Hewitt, 2026-11-12), worded as 9.2.2's AppleTalk Switch: Camera On and Camera Off,
    // the current one checked; then the cameras it covers, and any it cannot switch. Off takes the
    // camera away from every program at once; On asks for an administrator's password.
    function cameraMenuEntries() {
        let camera=manager.camera
        if(!camera.available)return [{text:"Camera Switch Unavailable",action:"none",name:"camera-none",enabled:false}]
        let entries=[{text:"Camera On",action:"camera-on",name:"camera-on",checked:!camera.off,enabled:!camera.changing},
                     {text:"Camera Off",action:"camera-off",name:"camera-off",checked:camera.off,enabled:!camera.changing},
                     {separator:true,action:"separator"}]
        if(camera.changing)entries.push({text:"Switching…",action:"none",name:"camera-status",enabled:false})
        else if(camera.error!=="")entries.push({text:camera.error,action:"none",name:"camera-status",enabled:false})
        if(!camera.cameras.length && !camera.others.length)
            entries.push({text:"No Camera Found",action:"none",name:"camera-status",enabled:false})
        for(let c of camera.cameras)
            entries.push({text:c.name+(camera.off && !c.blocked?" (Still On)":""),action:"none",heading:true,enabled:false,name:"camera-"+c.id})
        for(let name of camera.others)
            entries.push({text:name+" (Can’t Be Turned Off)",action:"none",heading:true,enabled:false,name:"camera-other"})
        return entries
    }
    // Monitor Resolution, as 9.2.2's: its control panel, a line, then each display's name in italics
    // over its resolutions, the current one marked with a bullet. Choosing one waits for Keep.
    function resolutionMenuEntries() {
        let entries=[{text:"Open Monitors Control Panel",action:"monitors",name:"resolution-open"},{separator:true,action:"separator"}]
        let outputs=manager.displaySwitchingAvailable?manager.displayOutputs:[]
        if(!outputs.length)return entries.concat([{text:"Resolution Unavailable",action:"none",name:"status",enabled:false}])
        let ready=!manager.displayRequestBusy && !manager.displayChangePending
        let hz=function(r){let v=r/1000;return (Math.abs(v-Math.round(v))<0.01?Math.round(v):v.toFixed(2))+"Hz"}
        let same=function(a,b){return !!a && !!b && a.width===b.width && a.height===b.height && a.refresh===b.refresh}
        for(let o of outputs) {
            entries.push({text:o.internal?"Built-in":o.label,action:"none",heading:true,enabled:false,name:"resolution-display-"+o.name})
            for(let m of o.modes||[])
                entries.push({text:m.width+" x "+m.height+", "+hz(m.refresh),action:"display-mode",bullet:same(m,o.mode),
                              id:{output:o.name,width:m.width,height:m.height,refresh:m.refresh},
                              name:"resolution-"+o.name+"-"+m.width+"x"+m.height+"@"+m.refresh,enabled:ready})
        }
        return entries
    }
    // Workspaces (Lily Hewitt, 2026-11-12): this screen's nine, the one showing checked, each with
    // the applications that have windows there. Choosing one shows it, as Command-1…9 do.
    function workspaceMenuEntries() {
        return manager.workspaceMenu(shellWorkspaceWindows()).map(function(w){
            let names=w.applications.length>3?w.applications.slice(0,3).concat(["…"]):w.applications
            return {text:"Workspace "+w.number+(names.length?" — "+names.join(", "):""),action:"show-workspace",
                    id:w.number,name:"workspace-"+w.number,checked:w.shown}
        })
    }
    function wifiNetworks() {return wifiAlert.service && wifiAlert.service.available?wifiAlert.service.networks:[]}
    // The networks iwd sees, strongest first (docs/wifi.md): choosing one joins it, asking for a
    // password if it needs one. Signal bars and a lock are drawn at the right of each row.
    function wifiMenuEntries() {
        let service=wifiAlert.service
        if(!service || !service.available)return []
        let networks=wifiNetworks()
        let entries=[{separator:true,action:"separator"}]
        if(!networks.length)entries.push({text:service.scanning?"Looking for Networks…":"No Networks Found",action:"none",name:"wifi-none",enabled:false})
        for(let network of networks.slice(0,12))
            entries.push({text:network.name+(network.busy==="joining"?" — Joining…":""),action:network.connected?"none":"wifi-join",id:network.path,
                          name:"wifi-network-"+network.name,checked:network.connected,bars:network.bars,secure:network.secure,
                          enabled:network.busy===""})
        let connected=networks.find(function(n){return n.connected})
        entries.push({separator:true,action:"separator"})
        if(connected) {
            entries.push({text:"Disconnect from “"+connected.name+"”",action:"wifi-disconnect",name:"wifi-disconnect"})
            if(connected.known)entries.push({text:"Forget “"+connected.name+"”…",action:"wifi-forget",id:connected.path,name:"wifi-forget"})
        }
        entries.push({text:service.scanning?"Scanning…":"Scan for Networks",action:"wifi-scan",name:"wifi-scan",enabled:!service.scanning})
        return entries
    }
    // The Battery module, as a PowerBook's Battery Monitor: the charge and an estimate, nothing to set.
    // The Handheld module: Handheld Daemon's own choices for this device (HandheldDaemon), each a
    // checked line under its heading, as the Mac OS 9 strip modules listed their settings.
    function handheldMenuEntries() {
        let service=manager.handheld, state=service.state||({})
        let entries=[{text:"Open Handheld Daemon…",action:"launch",id:"hhd-ui.desktop"}]
            .concat(service.controllerSwitchable?[{text:"Handheld…",action:"handheld",name:"handheld-panel"}]:[])
            .concat([{separator:true,action:"separator"}])
        if(!service.available)return entries.concat([
            {text:service.busy?"Checking…":"Handheld Daemon Unavailable",action:"none",name:"status",enabled:false}])
        let ready=!service.busy
        let choice=function(item,value,text,name){return {text:text,action:"handheld-set",id:{key:item.key,value:value},
                                                           name:name,checked:value===item.value,enabled:ready}}
        // "Controller: Xbox", its choices beside it, as in the menu bar's submenus.
        let setting=function(title,item,name){
            if(!item)return []
            let current=item.options.find(function(o){return o.value===item.value})
            return [{text:title+": "+(current?current.title:item.value),action:"submenu",name:name,enabled:ready,
                     children:item.options.map(function(o){return choice(item,o.value,o.title,"handheld-"+o.value)})}]
        }
        // The built-in controller On or Off first, as the Bluetooth module's power: Off lets an external
        // controller be player 1.
        if(service.controllerSwitchable)entries=entries.concat([
            {text:"Built-in Controller: "+(service.controllerOn?"On":"Off"),action:"none",name:"handheld-builtin-status",enabled:false},
            {text:service.controllerOn?"Turn Built-in Controller Off":"Turn Built-in Controller On",action:"handheld-builtin",
             id:service.controllerOn?0:1,name:"handheld-builtin",enabled:ready},
            {separator:true,action:"separator"}])
        entries=entries.concat(setting("Controller",state.controller,"handheld-controller"))
        if(state.tdp){
            let t=state.tdp, levels=[t.min,8,12,15,20,25,t.max,t.value].filter(function(w,i,all){return w>=t.min && w<=t.max && all.indexOf(w)===i})
            levels.sort(function(a,b){return a-b})
            let power=levels.map(function(w){return choice(t,w,w+" W","handheld-tdp-"+w)})
            if(state.boost)power=power.concat([{separator:true,action:"separator"},
                {text:"TDP Boost",action:"handheld-set",id:{key:state.boost.key,value:!state.boost.value},
                 name:"handheld-boost",checked:state.boost.value,enabled:ready}])
            entries.push({text:"Power: "+t.value+" W"+(state.boost&&state.boost.value?" (Boost)":""),action:"submenu",
                          name:"handheld-power",enabled:ready,children:power})
        }
        return entries.concat(setting("Fan",state.fan,"handheld-fan"),setting("Charge Limit",state.chargeLimit,"handheld-charge"))
    }
    function batteryMenuEntries() {
        let battery=manager.battery
        if(!battery || !battery.present)return [{text:"No Battery",action:"none",name:"status",enabled:false}]
        let time=function(minutes){let h=Math.floor(minutes/60),m=minutes%60
            return (h>0?h+" hr ":"")+m+" min"}
        let detail=battery.state==="Full"?"Fully Charged"
            :battery.charging?(battery.minutesRemaining>=0?"Charging — "+time(battery.minutesRemaining)+" until full":"Charging")
            :battery.pluggedIn?"Plugged In, Not Charging"
            :battery.minutesRemaining>=0?"About "+time(battery.minutesRemaining)+" remaining":"On Battery"
        return [{text:"Battery: "+battery.percent+"%",action:"none",name:"battery-level",enabled:false},
                {text:detail,action:"none",name:"battery-detail",enabled:false}]
    }
    // The Bluetooth module (docs/bluetooth.md): power, then the paired devices; choosing one
    // connects or disconnects it, as in the Bluetooth menus of later systems.
    function bluetoothMenuEntries() {
        let bluetooth=bluetoothPanel
        let open=[{text:"Open Bluetooth…",action:"bluetooth"},{separator:true,action:"separator"}]
        if(!bluetooth.ready)return open.concat([{text:"Bluetooth Unavailable",action:"none",name:"status",enabled:false}])
        let entries=open.concat([{text:"Bluetooth: "+(bluetooth.powered?"On":"Off"),action:"none",name:"status",enabled:false},
                                 {text:bluetooth.powered?"Turn Bluetooth Off":"Turn Bluetooth On",action:"bluetooth-power",id:bluetooth.powered?0:1,name:"bluetooth-power"}])
        if(!bluetooth.powered)return entries
        entries.push({separator:true,action:"separator"})
        if(!bluetooth.devices.length)entries.push({text:"No Paired Devices",action:"none",name:"bluetooth-none",enabled:false})
        for(let device of bluetooth.devices) {
            let state=device.busy==="connecting"?" — Connecting…":device.busy==="disconnecting"?" — Disconnecting…"
                     :device.connected && device.battery>=0?" — "+device.battery+"%":""
            entries.push({text:device.name+state,action:"bluetooth-toggle",id:device.path,name:"bluetooth-device-"+device.name,
                          checked:device.connected,enabled:device.busy===""})
        }
        return entries.concat([{separator:true,action:"separator"},{text:"Add Device…",action:"bluetooth-add",name:"bluetooth-add"}])
    }
    function openShellSubmenu(index, entries, sceneY) {
        submenuEntries=entries;submenuY=sceneY;openSubmenu=index
    }
    // Command-Shift-3 puts the whole desktop on the clipboard; Command-Shift-4 (or Command-Shift-P)
    // shows a crosshair, and the area dragged across goes on the clipboard (Mac OS's picture-to-clipboard keys).
    // The desktop is captured first, so the crosshair is never in the picture.
    function copyScreenshot(area) {
        if(manager.shellModal || manager.nativeDragging || screenshotArea.visible)return
        closeMenu()
        if(!manager.screenshots.capture()){statusMessage=manager.screenshots.error;return}
        if(area){screenshotArea.begin();return}
        if(!manager.screenshots.copy())statusMessage=manager.screenshots.error
        manager.screenshots.discard()
    }
    function takeScreenshot() {
        if(manager.shellModal || manager.nativeDragging)return
        closeMenu()
        if(manager.screenshots.capture())screenshotDialog.edit()
        else statusMessage=manager.screenshots.error
    }
    onWidthChanged:updateDesktopSize()
    onHeightChanged:updateDesktopSize()
    Component.onCompleted:{initializeSwitcherPositions();updateDesktopSize();if(manager.desktopActive)forceActiveFocus()}
    function menuX(index) {
        return menuBar ? menuBar.entryX(index) : menuArea.x+8
    }
    // The Appearance sound track (InterfaceSounds); silent unless the user imported one.
    function interfaceSound(tag) { if(manager.interfaceSounds)manager.interfaceSounds.play(tag) }
    function closeMenu(endTracking = true, sound = "mnuc") {
        let previous=exportPopup
        if(sound!=="" && (openMenu>=0 || previous))interfaceSound(sound)
        exportPopup=null;openMenu=-1;exportedRoot=-1;exportedGeneration=-1;openSubmenu=-1;stripModule="";trackedMenuContext=null;trackedBarKind="";menuOutput=""
        menuKeyboardMode=false;menuSelection=-1;submenuSelection=-1;navigatingSubmenu=false
        if(previous){previous.close();previous.destroy()}
        if(endTracking)manager.endMenu()
    }
    FontMetrics {id:menuFontMetrics;font.family:desktop.appearance.fontFamily;font.pixelSize:12;font.bold:desktop.menuFontBold}
    // Each menu as wide as 9.2.2 makes it (measured in Lily Hewitt's VM, 2026-12-31): the text 20 px in, then
    // 14 px to the edge (17 here, with this frame); with a key, 13 px (16) and the key column, its ⌘ 38 px
    // from the edge and any other modifiers left of it. No other minimum: 9.2.2's Help is 127 px wide.
    function shellMenuWidth(entries,exported) {
        let width=exported ? 180 : 60
        for(let entry of entries){
            if(entry.separator)continue
            let text=exported ? entry.label : entry.text
            let key=entry.key || ""
            let right=17
            if(key){
                const parts=menuKeyParts(key)
                right=16+menuKeyColumn+Math.max(0,Math.ceil(menuModifiersWidth(parts.modifiers)-menuFontMetrics.advanceWidth("⌘")))
            } else if(entry.children || entry.bars) right=29
            width=Math.max(width,Math.ceil(menuFontMetrics.advanceWidth(text || ""))+(entry.glyph || entry.swatch ? 39 : 20)+right)
        }
        return Math.min(menuArea.width/barScale,width)
    }
    // The ⌘ column: it starts 38 px from the menu's right edge, as 9.2.2 draws keys.
    readonly property int menuKeyColumn: 38
    // A key as 9.2.2 lays it out: its modifiers (⌃⌥⇧⌘) end where the key itself starts.
    // A hollow shift arrow, as large and placed as 9.2.2's in its menus (12x9; the font has no ⇧):
    // [x, y, opacity]. Our own drawing, not Apple's pixels.
    readonly property var menuShiftGlyph: [[5,0,1],[6,0,1],[4,1,1],[7,1,1],[3,2,1],[8,2,1],[2,3,1],[9,3,1],[1,4,1],[10,4,1],[0,5,1],[1,5,1],[2,5,1],[3,5,1],[8,5,1],[9,5,1],[10,5,1],[11,5,1],[3,6,1],[8,6,1],[3,7,1],[8,7,1],[3,8,1],[4,8,1],[5,8,1],[6,8,1],[7,8,1],[8,8,1]]
    // How wide a key's modifiers draw: the ⇧ is the 12 px arrow and 2 px of space; the rest are the font's.
    function menuModifiersWidth(modifiers) {
        let width=0
        for(const c of modifiers)width+=c==="⇧" ? 14 : menuFontMetrics.advanceWidth(c)
        return width
    }
    function menuKeyParts(key) {
        let at=0
        while(at<key.length && "⌃⌥⇧⌘".indexOf(key[at])>=0)at++
        return {modifiers:key.slice(0,at),key:key.slice(at)}
    }
    function populate(menu, entries, generation, revision) {
        menu.width=desktop.shellMenuWidth(entries,true)
        const owner=broker, output=menuOutput, expected=trackedMenuContext
        for (let entry of entries) {
            if (!entry.visible) continue
            if (entry.separator) {menu.addItem(separatorFactory.createObject(menu.contentItem));continue}
            if (entry.children.length > 0) {
                let submenu=menuFactory.createObject(menu,{title:entry.label,rootMenu:false,enabled:entry.enabled})
                populate(submenu,entry.children,generation,revision);menu.addMenu(submenu)
            } else {
                let item=itemFactory.createObject(menu.contentItem,{objectName:"menu-command-"+entry.id,text:entry.label,enabled:entry.enabled,checkable:entry.checkable,checked:entry.checked})
                let identity=entry.id
                item.triggered.connect(function(){
                    if(owner===desktop.broker && (!expected ||
                        (manager.activeWindowId===expected.window && desktop.sameMenuTarget(output,expected))))
                        owner.invoke(identity,generation,revision)
                    desktop.closeMenu(true,"mnus")
                })
                menu.addItem(item)
            }
        }
    }
    function clearEntries(menu) {
        // Qt Quick Menu has takeItem/takeMenu; QWidget's clear() is not its API.
        while(menu.count > 0) {
            let index=menu.count-1
            let submenu=menu.menuAt(index)
            if(submenu) {menu.takeMenu(index).destroy()}
            else {let item=menu.takeItem(index);if(item)item.destroy()}
        }
    }
    function sameMenuTarget(output,expected) {
        const context=contextFor(output)
        return barFor(output)?.output.name===output && context.window===expected.window &&
            shellForOutput(output,context)===expected.shell
    }
    function showMenu(index) { showMenuOn(index,menuOutput) }
    function showMenuOn(index, output) {
        const bar=barFor(output)
        if(!bar || manager.shellModal)return
        const scoped=multipleMenuBars ? bar.output.name : ""
        const entries=bar.entries
        if(index<entries.length && entries[index].enabled===false)return
        if(openMenu===index && menuOutput===scoped){closeMenu();return}
        closeMenu(false,"")
        menuOutput=scoped
        if(scoped && index>0 && index<entries.length) {
            const context=contextFor(scoped)
            const shell=shellForOutput(scoped,context)
            if(context.window) {
                if(!manager.activateMonitorWindow(scoped,context.window)){closeMenu();return}
            } else if(shell)bringShellWindowForward(shell)
            else if(!manager.activateDesktopOn(scoped)){closeMenu();return}
            // Activating a client may end the old tracking token.
            menuOutput=scoped
            if(!sameMenuTarget(scoped,{window:context.window,shell:shell})){closeMenu();return}
            trackedMenuContext={window:context.window,shell:shell}
        }
        if(manager.shellModal || (index < barEntries.length && barEntries[index].enabled===false)){closeMenu();return}
        if (openMenu === index) closeMenu()
        else {
            manager.beginMenu()
            trackedBarKind=index===entries.length ? "application" : index===entries.length+1 ? "keyboard" : entries[index]?.kind || ""
            openMenu=index
            interfaceSound("mnuo")
            if(index < barEntries.length && barEntries[index].kind === "export") {
                let entry=barEntries[index];exportedRoot=entry.id;exportedGeneration=broker.generation
                exportPopup=menuFactory.createObject(desktop,{rootMenu:true})
                populate(exportPopup,entry.children,broker.generation,broker.revision)
                exportPopup.popup(Math.max(menuArea.x,Math.min(menuX(index),barRight-exportPopup.width*barScale)),barBottom);broker.prepare(entry.id)
            }
        }
    }
    Component {id:menuFactory;Menu {id:exportedMenu;property bool rootMenu:false; width:240;padding:1;scale:desktop.barScale;transformOrigin:Popup.TopLeft; font.pixelSize:12; font.family:desktop.appearance.fontFamily; font.bold:desktop.menuFontBold;enabled:!desktop.broker.busy && !desktop.broker.interactionBlocked
        background:Rectangle{color:"#ddd";border.color:"black"}
        // A submenu's own row is made by the Menu: the same row as a command, or it took the
        // style's padding and sat left of the others (Lily Hewitt's Konsole Edit menu, 2026-11-09).
        delegate:itemFactory
        onClosed:if(rootMenu && desktop.exportPopup===exportedMenu){
            // Qt may close its popup before delivering the MenuItem trigger.
            // Keep the captured output and provider through that dispatch.
            Qt.callLater(function(){
                if(desktop.exportPopup===exportedMenu)desktop.closeMenu()
            })
        }
    }}
    Component {id:itemFactory;MenuItem {id:nativeItem;height:16
        contentItem:Text{text:nativeItem.text;textFormat:Text.PlainText;elide:Text.ElideRight;leftPadding:20;rightPadding:15;verticalAlignment:Text.AlignVCenter;font.family:desktop.appearance.fontFamily;font.bold:desktop.menuFontBold;font.pixelSize:12;color:!nativeItem.enabled?"#777":nativeItem.highlighted?"white":"black"}
        background:Rectangle{color:nativeItem.highlighted?desktop.menuAccent:"#ddd"}
    }}
    Component {id:separatorFactory;MenuSeparator{padding:0;contentItem:Item{implicitWidth:200;implicitHeight:4
        Rectangle{y:2;width:parent.width;height:1;color:"#888"}
        Rectangle{y:3;width:parent.width;height:1;color:"white"}}}}
    Connections {target:broker;function onChanged(){
        // Provider roots can arrive/relabel while a fallback menu is open. Never
        // reinterpret that old index as a different menu's commands.
        if(!desktop.menuContext.desktop && desktop.openMenu>0 && desktop.openMenu<desktop.barEntries.length && desktop.exportedRoot<0){desktop.closeMenu();return}
        if(desktop.exportPopup && desktop.exportedRoot>=0){
            if((desktop.menuOutput && broker.generation!==desktop.exportedGeneration) ||
               (desktop.trackedMenuContext && !desktop.sameMenuTarget(desktop.menuOutput,desktop.trackedMenuContext))){
                desktop.closeMenu();return
            }
            let entry=broker.menus.find(function(e){return e.id===desktop.exportedRoot})
            let index=desktop.barEntries.findIndex(function(e){return e.kind==="export" && e.id===desktop.exportedRoot})
            if(!entry || index<0){desktop.closeMenu();return}
            desktop.openMenu=index
            desktop.clearEntries(desktop.exportPopup);desktop.populate(desktop.exportPopup,entry.children,broker.generation,broker.revision)
        }
    }}
    // Mouse-open sticky menus retain 9.2.2's key-to-dismiss behavior. F10 is an
    // explicit modern keyboard-access mode; its arrows/Enter never reach a client. It is the
    // desktop's only while the desktop has the keyboard: an application keeps its own F10
    // (Ymir's Settings, Midnight Commander's and htop's Quit; taken from them since 2026-11-08).
    Binding {target:manager;property:"shellMenuOpen";value:(desktop.openMenu>=0 && desktop.exportedRoot<0) || desktop.stripModule!==""}
    Binding {target:manager;property:"shellMenuKeyboardMode";value:desktop.menuKeyboardMode}
    Connections {target:manager
        function onShellMenuKeyPressed(){desktop.closeMenu()}
        function onShellMenuNavigation(key){desktop.navigateMenu(key)}
    }
    function selectableMenuIndex(entries,from,step) {
        for(let n=0;n<entries.length;++n){
            from=(from+step+entries.length)%entries.length
            if(!entries[from].separator && entries[from].enabled!==false)return from
        }
        return -1
    }
    function navigateMenu(key) {
        let entries=navigatingSubmenu ? submenuEntries : stripModule!=="" ? stripMenu.entries : shellMenuEntries(openMenu)
        let selected=navigatingSubmenu ? submenuSelection : menuSelection
        if(key===Qt.Key_Up || key===Qt.Key_Down || key===Qt.Key_Home || key===Qt.Key_End){
            let step=key===Qt.Key_Up || key===Qt.Key_End ? -1 : 1
            if(key===Qt.Key_Home || key===Qt.Key_End || selected<0)selected=step===1 ? -1 : 0
            selected=selectableMenuIndex(entries,selected,step)
            if(navigatingSubmenu)submenuSelection=selected
            else {menuSelection=selected;openSubmenu=-1}
            return
        }
        if(key===Qt.Key_Left && navigatingSubmenu){navigatingSubmenu=false;openSubmenu=-1;submenuSelection=-1;return}
        let entry=entries[selected]
        if((key===Qt.Key_Right || key===Qt.Key_Return || key===Qt.Key_Enter || key===Qt.Key_Space) && entry && entry.children){
            let owner=stripModule!=="" ? stripMenu : popup
            let at=owner.y+1
            for(let i=0;i<selected;++i)at+=entries[i].separator ? 4 : 16
            openShellSubmenu(selected,entry.children,at)
            navigatingSubmenu=true;submenuSelection=selectableMenuIndex(entry.children,-1,1)
            return
        }
        if(key===Qt.Key_Left || key===Qt.Key_Right){
            if(stripModule!=="")return
            let step=key===Qt.Key_Right ? 1 : -1
            let next=openMenu
            for(let n=0;n<=barEntries.length;++n){
                next=(next+step+barEntries.length+1)%(barEntries.length+1)
                if(next===barEntries.length || barEntries[next].enabled!==false)break
            }
            showMenu(next);menuKeyboardMode=true;return
        }
        if((key===Qt.Key_Return || key===Qt.Key_Enter || key===Qt.Key_Space) && entry && entry.enabled!==false && !entry.separator)
            chooseShellEntry("desktop-command-"+(entry.name || entry.action),entry.action,entry.id)
    }
    Shortcut {sequence:"F10";autoRepeat:false
        enabled:manager.desktopActive && !manager.shellModal && !manager.nativeDragging && !manager.windowMoveActive
        onActivated:{desktop.showMenuOn(0,manager.focusedOutput());desktop.menuKeyboardMode=true}}
    // The menu commands' keys (MenuShortcuts): each runs its menu item while that item is in one of the
    // desktop's menus and can be chosen, so a key never does what its menu wouldn't.
    // (A Shortcut finds its window through its parent item, so each sits in an empty Item.)
    Repeater {
        model:manager.menuShortcuts.commands
        delegate:Item {
            required property var modelData
            Shortcut {
                objectName:"menu-shortcut-"+modelData.id
                sequences:desktop.shortcutSequences(modelData.sequence);autoRepeat:false
                enabled:modelData.sequence!=="" && !manager.shellModal && !manager.menuOpen && !manager.nativeDragging &&
                        desktop.commandAvailable(modelData.id)
                onActivated:desktop.runMenuCommand(modelData.id)
                onActivatedAmbiguously:activated()
            }
        }
    }
    // Hide has no key in 9.2.2; Command-H hides an application (this desktop's), except where the
    // Finder's File menu takes it for Search Internet.
    Shortcut {sequence:"Meta+H";enabled:!manager.shellModal && !desktop.commandAvailable("file.search-internet");onActivated:manager.hideApplication()}
    // Command-? opens the Help Center, as on a Mac (? is Shift-/ on most layouts).
    // A shifted chord has several spellings (Command-Shift-3 is also Command-#). A real keyboard's
    // layout offers Qt all of them, so more than one listed sequence matches and Qt reports the
    // match as ambiguous instead of activating it: both signals do the same (Lily Hewitt, 2026-11-02:
    // the screenshot keys did nothing; the tests' synthetic keys carry no layout and matched once).
    Shortcut {sequences:["Meta+?","Meta+Shift+?","Meta+Shift+/"];autoRepeat:false;enabled:!manager.shellModal && !manager.nativeDragging && !desktop.commandAvailable("help.mac-help")
              onActivated:{desktop.closeMenu();desktop.showHelp("welcome")}
              onActivatedAmbiguously:activated()}
    // Frees a pointer that a game locked or confined. Only bound while one is captured, so the
    // chord otherwise reaches the application. See docs/relative-pointer-plan.md.
    Shortcut {sequence:"Ctrl+Alt+Escape";autoRepeat:false;enabled:manager.pointerCaptured;onActivated:manager.releasePointerCapture()}
    // Super is Command (Lily Hewitt, D06); Command-D stays Duplicate, so Applications keeps Lily Hewitt's Alt+D.
    // The other Alt forms are their earlier explicit requests, kept as aliases.
    Shortcut {sequence:"Alt+D";autoRepeat:false;enabled:!manager.shellModal && !manager.nativeDragging;onActivated:{desktop.closeMenu();desktop.browseApplications("")}}
    Shortcut {sequences:["Meta+Q","Alt+Q"];autoRepeat:false;enabled:!manager.shellModal && !manager.menuOpen && !manager.nativeDragging;onActivated:manager.requestQuitActiveApplication()}
    Shortcut {sequences:["Meta+Shift+S","Alt+Shift+S"];autoRepeat:false;enabled:!manager.shellModal && !manager.nativeDragging;onActivated:desktop.takeScreenshot()}
    // Shift-3 and Shift-4 arrive as # and $ on most layouts.
    Shortcut {sequences:["Meta+Shift+3","Meta+Shift+#","Meta+#"];autoRepeat:false;enabled:!manager.shellModal && !manager.nativeDragging
              onActivated:desktop.copyScreenshot(false);onActivatedAmbiguously:activated()}
    Shortcut {sequences:["Meta+Shift+4","Meta+Shift+$","Meta+$"];autoRepeat:false;enabled:!manager.shellModal && !manager.nativeDragging
              onActivated:desktop.copyScreenshot(true);onActivatedAmbiguously:activated()}
    // Command-Shift-P does the same as Command-Shift-4 (Lily Hewitt, 2026-11-04). Command-P stays Print.
    Shortcut {sequence:"Meta+Shift+P";autoRepeat:false;enabled:!manager.shellModal && !manager.nativeDragging
              onActivated:desktop.copyScreenshot(true);onActivatedAmbiguously:activated()}
    Shortcut {sequence:"Escape";enabled:manager.desktopActive && !manager.shellModal && (desktopFiles.dragging || desktopFiles.selecting);onActivated:desktopFiles.selecting ? desktopFiles.cancelSelection() : desktopFiles.cancelDrag()}
    // Typing on the active desktop selects an icon by name (DesktopItems::typeSelect); letters
    // typed within a second of each other build one name, as in the 9.2.2 Finder.
    property string typedName: ""
    Timer {id:typedNameTimer;interval:1000;onTriggered:desktop.typedName=""}
    Keys.onPressed:function(event){
        if(!manager.desktopActive || manager.menuOpen || manager.shellModal || desktopFiles.busy ||
           (event.modifiers & (Qt.ControlModifier|Qt.AltModifier|Qt.MetaModifier)) ||
           event.text.length!==1 || event.text<" " || event.text==="\u007f")return
        desktop.typedName+=event.text
        typedNameTimer.restart()
        desktopFiles.typeSelect(desktop.typedName)
        event.accepted=true
    }
    // Control Strip ▸ Hot key to show/hide: Command-Control-S, wherever the keyboard is.
    Shortcut {sequence:"Meta+Ctrl+S";autoRepeat:false;enabled:desktop.appearance.controlStripHotKey && !manager.shellModal
              onActivated:desktop.appearance.apply(desktop.appearance.shadeDuration,!desktop.appearance.controlStripVisible)}
    Connections {
        target: manager
        function onErrorOccurred(message) { desktop.statusMessage = message }
        function onOpenWithRequested(document) {desktop.browseApplications(document)}
        function onControlPanelRequested(action) {desktop.dispatchShellCommand(action,0)}
        function onFocusDesktop() {
            let w=desktop.frontShellWindow
            if(desktop.multipleMenuBars) {
                const output=manager.focusedOutput()
                // A screen with no selection recorded (its record went with a display change)
                // keeps the keys in its front Platinum window, not the desktop behind it:
                // after the Monitors Keep dialog, Escape and typing went nowhere (2026-12-26).
                if(!w || desktop.shellSelections[output]!==undefined ||
                        manager.screenAt(Qt.rect(w.x,w.y,w.width,w.height))!==output)
                    w=desktop.shellForOutput(output,desktop.contextFor(output))
            }
            if(w && w.visible && w.front)w.forceActiveFocus();else desktop.forceActiveFocus()
        }
        function onContextChanged() {
            desktop.monitorRevision++
            if(desktop.openMenu>=0 && desktop.menuOutput && (!desktop.multipleMenuBars ||
                desktop.barFor(desktop.menuOutput)?.output.name!==desktop.menuOutput ||
                (desktop.trackedMenuContext && !desktop.sameMenuTarget(desktop.menuOutput,desktop.trackedMenuContext))))
                desktop.closeMenu()
            else if(!manager.menuOpen && (desktop.openMenu>=0 || desktop.exportPopup || desktop.stripModule!==""))desktop.closeMenu(false)
        }
        function onDisplayLayoutChanged() {
            // menuOutput still names the old display when Extend drops to one screen.
            if(desktop.openMenu>=0 && (desktop.menuOutput || desktop.multipleMenuBars))desktop.closeMenu()
        }
    }
    // While a menu bar or Control Strip menu is open, a click anywhere else (a window included)
    // only closes it, as in Mac OS 9. Above windows; below the strip, the menu bar and menus.
    MouseArea {
        objectName:"menu-dismiss";anchors.fill:parent;z:7999;acceptedButtons:Qt.AllButtons
        visible:(desktop.openMenu>=0 && desktop.exportedRoot<0) || desktop.stripModule!==""
        onPressed:desktop.closeMenu()
    }
    MouseArea { objectName:"desktopBackground";anchors.fill: parent; enabled:!manager.shellModal;acceptedButtons:Qt.LeftButton|Qt.RightButton
        onPressed:function(mouse){
            if(!desktopFiles.acceptsPoint(Math.round(mouse.x),Math.round(mouse.y)) ||
                desktop.isWindowPoint(mouse.x,mouse.y)){mouse.accepted=false;return}
            desktop.closeMenu()
            if(!desktop.selectDesktopAt(mouse.x,mouse.y)){mouse.accepted=false;return}
            if(mouse.button===Qt.RightButton){desktopFiles.clearSelection();desktop.showDesktopContext(mouse.x,mouse.y,false)}
            else if(!desktopFiles.beginSelection(Math.round(mouse.x),Math.round(mouse.y),Boolean(mouse.modifiers & (Qt.ShiftModifier|Qt.ControlModifier))))mouse.accepted=false
        }
        onPositionChanged:function(mouse){if(pressed && desktopFiles.selecting)desktopFiles.updateSelection(Math.round(mouse.x),Math.round(mouse.y))}
        onReleased:function(mouse){if(mouse.button===Qt.LeftButton)desktopFiles.endSelection()}
        onCanceled:desktopFiles.cancelSelection()
    }
    Rectangle {
        objectName:"desktop-selection-rectangle";z:0.5
        visible:desktopFiles.selecting && (width>1 || height>1)
        x:desktopFiles.selectionRect.x;y:desktopFiles.selectionRect.y
        width:desktopFiles.selectionRect.width;height:desktopFiles.selectionRect.height
        color:"#18333366";border.color:"#222";border.width:1
    }
    Repeater {
        model: desktop.desktopFiles
        delegate: Item {
            id: desktopEntry
            required property string entryKey
            required property string entryName
            required property string entryKind
            required property int itemX
            required property int itemY
            required property bool isSelected
            required property string labelColor
            objectName:"desktop-entry-"+entryName
            // General Controls ▸ Show Desktop when in background: off, the icons go while another
            // application is in front, and come back with the Finder.
            visible:desktop.appearance.general.showDesktop || manager.desktopActive || manager.activeApplication==="Finder"
            z:desktopFiles.dragging && desktopEntry.isSelected ? 10000 : 0
            readonly property bool small:desktopFiles.itemSize.height<40
            x:itemX;y:itemY;width:desktopFiles.itemSize.width;height:desktopFiles.itemSize.height
            // View ▸ as Buttons: a raised square button behind the icon, as 9.2.2 draws the desktop's buttons.
            Rectangle {
                objectName:"desktop-button-"+desktopEntry.entryName
                visible:manager.finderPreferences.desktopButtons && !desktopEntry.small
                x:(parent.width-width)/2;y:-2;width:46;height:43
                color:desktopEntry.isSelected && manager.desktopActive ? "#7a7aa6" : "#ddd";border.color:"black"
                Rectangle {x:1;y:1;width:parent.width-3;height:1;color:desktopEntry.isSelected && manager.desktopActive ? "#555577" : "white"}
                Rectangle {x:1;y:1;width:1;height:parent.height-3;color:desktopEntry.isSelected && manager.desktopActive ? "#555577" : "white"}
                Rectangle {x:2;y:parent.height-2;width:parent.width-3;height:1;color:"#888"}
                Rectangle {x:parent.width-2;y:2;width:1;height:parent.height-3;color:"#888"}
            }
            DesktopIcon {
                x:desktopEntry.small ? -9 : (parent.width-width)/2;y:desktopEntry.small ? -8 : 3
                scale:desktopEntry.small ? 0.5 : 1
                kind:desktopEntry.entryKind;selected:desktopEntry.isSelected && manager.desktopActive;labelColor:desktopEntry.labelColor;personalFolder:manager.personalAssets;full:desktopEntry.entryKind==="trash" && desktopFiles.trashFull}
            Rectangle {x:desktopEntry.small?0:29;y:0;width:desktopEntry.small?18:42;height:desktopEntry.small?18:42;color:"transparent";border.color:"#111";border.width:2;visible:desktopFiles.dropTarget===desktopEntry.entryKey}
            Rectangle {
                objectName:"desktop-label-"+desktopEntry.entryName
                x:desktopEntry.small ? entryLabel.x-2 : entryLabel.x+Math.floor((entryLabel.width-entryLabel.contentWidth)/2)-2;y:entryLabel.y
                width:Math.ceil(entryLabel.contentWidth)+4;height:Math.min(30,Math.ceil(entryLabel.contentHeight)+1)
                color:desktopEntry.isSelected?(manager.desktopActive?"black":"#8995a2"):"white"
            }
            Text {id:entryLabel;x:desktopEntry.small?22:2;y:desktopEntry.small?2:43;width:desktopEntry.small?parent.width-24:96;height:Math.min(30,implicitHeight+2);text:desktopEntry.entryName;textFormat:Text.PlainText;horizontalAlignment:desktopEntry.small?Text.AlignLeft:Text.AlignHCenter;wrapMode:desktopEntry.small?Text.NoWrap:Text.Wrap;elide:Text.ElideRight;maximumLineCount:desktopEntry.small?1:2
                color:desktopEntry.isSelected?"white":"black";font.italic:desktopEntry.entryKind==="link";font.pixelSize:12}
            MouseArea {
                anchors.fill:parent
                acceptedButtons:Qt.LeftButton|Qt.RightButton
                enabled:!manager.shellModal && !desktopFiles.busy
                property point previousPointer
                property point pressPointer
                property bool moved:false
                onPressed:function(mouse){
                    desktop.closeMenu()
                    const at=mapToItem(desktop,mouse.x,mouse.y)
                    if(!desktop.selectDesktopAt(at.x,at.y)){mouse.accepted=false;return}
                    if(mouse.button===Qt.RightButton){
                        if(!desktopEntry.isSelected)desktopFiles.select(desktopEntry.entryKey)
                        let point=mapToItem(desktop,mouse.x,mouse.y)
                        desktop.showDesktopContext(point.x,point.y,true)
                        return
                    }
                    desktopFiles.select(desktopEntry.entryKey,Boolean(mouse.modifiers & Qt.ShiftModifier))
                    desktopFiles.beginDrag()
                    previousPointer=mapToItem(desktop,mouse.x,mouse.y);pressPointer=previousPointer;moved=false
                }
                onPositionChanged:function(mouse){
                    if(!pressed || !desktopFiles.dragging)return
                    let p=mapToItem(desktop,mouse.x,mouse.y)
                    if(!moved && Math.abs(p.x-pressPointer.x)+Math.abs(p.y-pressPointer.y)<6)return
                    moved=true;desktopFiles.moveSelected(Math.round(p.x-previousPointer.x),Math.round(p.y-previousPointer.y));desktopFiles.updateDropTarget(Math.round(p.x),Math.round(p.y));manager.updateDesktopDragTarget(Math.round(p.x),Math.round(p.y));previousPointer=p
                }
                onReleased:function(mouse){if(mouse.button!==Qt.LeftButton)return;if(moved){let p=mapToItem(desktop,mouse.x,mouse.y);manager.finishDesktopDrag(Math.round(p.x),Math.round(p.y),Boolean(mouse.modifiers & (Qt.AltModifier|Qt.ControlModifier)))}else{desktopFiles.cancelDrag()
                    // A button opens with one click.
                    if(manager.finderPreferences.desktopButtons && !(mouse.modifiers & Qt.ShiftModifier))desktopFiles.openSelected()}}
                onCanceled:desktopFiles.cancelDrag()
                onDoubleClicked:function(mouse){const at=mapToItem(desktop,mouse.x,mouse.y);if(desktop.selectDesktopAt(at.x,at.y)){desktopFiles.select(desktopEntry.entryKey);desktopFiles.openSelected()}}
            }
            HoverHandler {
                enabled:manager.finderPreferences.balloons
                onHoveredChanged:desktop.hoverBalloon(desktopEntry,hovered,desktop.iconBalloon(desktopEntry),desktopEntry.width/2,desktopEntry.small?4:8)
            }
        }
    }
    Item {
        z:9999;visible:manager.nativeDragging
        x:manager.nativeDragPosition.x-12;y:manager.nativeDragPosition.y-12
        WaylandQuickItem { surface:manager.nativeDragIcon;inputEventsEnabled:false;focusOnClick:false
            scale:manager.hostScale/(output?output.scaleFactor:1);transformOrigin:Item.TopLeft }
        Rectangle {x:8;y:8;width:13;height:14;visible:manager.nativeDragCopy;color:"white";border.color:"#111"
            Text {anchors.centerIn:parent;text:"+";font.pixelSize:12;color:"black"}
        }
    }
    Repeater {
        id:windowFrames
        model: manager
        delegate: WindowRoll {
            id: frame
            required property var record
            objectName: "frame-"+record.id
            // A client's full screen covers the desktop without chrome; while it
            // is active it also covers the menu bar and Control Strip.
            readonly property bool chrome: record.serverDecorated && !record.fullScreen
            // A Finder pop-up window (View ▸ as Pop-up Window): a tab in place of the title bar.
            // Closed, only the tab shows, on the bottom of its screen, above other windows.
            readonly property bool popUp: chrome && record.popUp
            readonly property bool tabOnly: popUp && !record.popUpOpen
            readonly property int bodyTop: popUp ? 19 : 0
            topExtra: popUp ? 13 : 0
            x: record.fullScreen ? record.fullScreenRect.x : record.x; y: record.fullScreen ? record.fullScreenRect.y : record.y
            z: record.fullScreen && record.active ? 10002 : tabOnly ? 7000 : record.layer
            width: record.width + (chrome ? 6 : 0)
            contentHeight:record.height;serverDecorated:chrome;collapsed:record.collapsed
            animationDuration:desktop.appearance.shadeDuration
            onAnimatingChanged:manager.setShadeInMotion(record.id,animating)
            visible: record.shown
            focus: record.active && !manager.menuOpen && !record.collapsed && !animating && !manager.shellModal
            enabled: !manager.shellModal
            onXChanged: if (!record.fullScreen && Math.round(x) !== record.x) manager.moveWindow(record.id, Math.round(x), Math.round(y))
            onYChanged: if (!record.fullScreen && Math.round(y) !== record.y) manager.moveWindow(record.id, Math.round(x), Math.round(y))
            Item {
                // The frame's body: the whole frame, or below a pop-up's tab.
                visible: frame.chrome && !frame.tabOnly
                y: frame.bodyTop; width: parent.width; height: parent.height - y
                Rectangle {x: 3; y: 3; width: parent.width; height: parent.height; color: "#50000000" }
                Rectangle {anchors.fill: parent; color: record.active ? "#ccc" : "#ddd"; border.width: 1; border.color: record.active ? "#000" : "#555" }
                // The active Platinum bevel is light above/left and dark below/right.
                // Inactive windows have a flat field and a single gray outline.
                Rectangle {visible:record.active; x:1;y:1;width:parent.width-3;height:1;color:"#fff"}
                Rectangle {visible:record.active; x:1;y:2;width:1;height:parent.height-4;color:"#fff"}
                Rectangle {visible:record.active; x:parent.width-2;y:2;width:1;height:parent.height-3;color:"#999"}
                Rectangle {visible:record.active; x:2;y:parent.height-2;width:parent.width-4;height:1;color:"#999"}
            }
            PopUpTab {
                id: popUpTab
                // Above the content: the grips lie over its header's corners.
                z: 2
                visible: frame.popUp
                window: record; frameItem: frame; sessionManager: manager
                fontFamily: desktop.appearance.fontFamily; bold: desktop.menuFontBold
                icon: manager.applicationIcon("shell:folder")
            }
            Rectangle {
                id: titlebar
                visible: frame.chrome && !frame.popUp
                x: 2; y: 2; width: parent.width-4; height: 18
                color: record.active ? "#ccc" : "#ddd"
                HoverHandler {
                    id: titleHover
                    enabled: manager.finderPreferences.balloons
                    onHoveredChanged: desktop.hoverBalloon(titlebar, hovered, record.active ? "title-bar" : "inactive-window",
                                                           titlebar.width/2, 9)
                    onPointChanged: if (hovered) desktop.hoverBalloon(titlebar, true, record.active ? "title-bar" : "inactive-window",
                                                                      point.position.x, 9)
                }
                Repeater {
                    model: record.modal || !record.active ? 0 : 6
                    Item {
                        required property int index
                        // Reference: six white/dark pairs at frame y+4 through y+15.
                        // Offset the dark row right by one pixel to bevel each stripe.
                        x: closeControls.visible ? 19 : 2; y: 2+index*2
                        width: Math.max(0,(rightControls.visible ? rightControls.x-5 : titlebar.width-3)-x); height:2
                        Rectangle {width:parent.width;height:1;color:"#fff"}
                        Rectangle {x:1;y:1;width:parent.width;height:1;color:"#777"}
                    }
                }
                MouseArea {
                    objectName:"title-bar-"+record.id
                    anchors.fill: parent
                    // Two clicks: WindowShade, at once. A right-click (Lily Hewitt, 2026-11-16; it was a
                    // third click): the window fills the screen, or returns to where it was.
                    acceptedButtons: Qt.LeftButton | Qt.RightButton
                    onPressed: function(mouse) {
                        manager.activate(record.id)
                        if(mouse.button===Qt.RightButton){
                            manager.fillScreen(record.id,mapToItem(desktop,mouse.x,mouse.y))
                            return
                        }
                        manager.beginWindowMove(record.id,mapToItem(desktop,mouse.x,mouse.y))
                    }
                    // Released at the very bottom of the screen, a Finder window becomes a pop-up.
                    onReleased:function(mouse){if(mouse.button!==Qt.LeftButton)return
                        manager.finishWindowMove(record.id)
                        manager.dropAtScreenBottom(record.id,mapToItem(desktop,mouse.x,mouse.y))}
                    onCanceled:manager.finishWindowMove(record.id,false)
                    onDoubleClicked:function(mouse){
                        if(mouse.button!==Qt.LeftButton)return
                        manager.finishWindowMove(record.id,false)
                        if(record.canShade && desktop.appearance.doubleClickCollapse)manager.shade(record.id)
                    }
                }
                Rectangle {
                    anchors.centerIn: parent; width: Math.min(caption.implicitWidth+18,parent.width-(record.modal?12:120)); height: 18; color: titlebar.color
                    Text { id: caption; anchors.centerIn: parent; width: parent.width-8; elide: Text.ElideRight; horizontalAlignment: Text.AlignHCenter; text: record.title;textFormat:Text.PlainText; color: record.active ? "#111" : "#777"; font.pixelSize: 12; font.bold: false }
                }
                Row {
                    id: closeControls
                    objectName:"close-box-"+record.id
                    visible:record.hasCloseBox && record.active;x: 2; y: 2
                    TitleBox { objectName:"close-box-button-"+record.id; kind:"close"; onActivated:manager.closeWindow(record.id)
                               HoverHandler {enabled:manager.finderPreferences.balloons;onHoveredChanged:desktop.hoverBalloon(parent,hovered,"close-box",6,6)} }
                }
                Row {
                    id: rightControls
                    visible:record.active && (record.canZoom || record.canShade)
                    anchors.right: parent.right; anchors.rightMargin: 2; y: 2; spacing: 3
                    TitleBox {objectName:"zoom-box-"+record.id;visible:record.canZoom && record.active;kind:"zoom";onActivated:manager.zoom(record.id,mapToItem(desktop,width/2,height/2))
                              HoverHandler {enabled:manager.finderPreferences.balloons;onHoveredChanged:desktop.hoverBalloon(parent,hovered,"zoom-box",6,6)}}
                    TitleBox {objectName:"shade-box-"+record.id;visible:record.canShade && record.active;kind:"shade";onActivated:manager.shade(record.id)
                              HoverHandler {enabled:manager.finderPreferences.balloons;onHoveredChanged:desktop.hoverBalloon(parent,hovered,"collapse-box",6,6)}}
                }
            }
            ClientSurface {
                id: client
                objectName: "client-"+record.id
                hostScale: manager.hostScale
                screens: manager.displayOutputs
                deferDragRelease:manager.nativeDragOnDesktop
                // A self-decorated window's own shadow lies outside its position (Chromium could
                // not reach the menu bar: Lily Hewitt, 2026-10-22).
                x: frame.chrome ? 3 : -record.contentOffset.x; y: frame.chrome ? 23 + frame.topExtra : -record.contentOffset.y
                shellSurface: record.shell
                // Qt's shell integration mutates moveItem on fullscreen ack,
                // sometimes before its view has the requested output. Keep
                // those writes off the frame's policy-owned QML bindings.
                moveItem: clientMoveProxy
                visible: frame.reveal > 0 && !frame.tabOnly
                inputEventsEnabled: visible && !record.collapsed && !frame.animating && record.active && !manager.menuOpen && !manager.shellModal
                focus: frame.focus
                focusOnClick: false
                autoCreatePopupItems: true
                Connections {target:manager;function onFocusWindow(id){if(id===record.id && client.visible && !frame.animating)client.takeFocus()}}
                // A negative key is sent bare (Clear is Delete); others as Command chords.
                Connections {target:desktop;function onEditCommand(id,key){if(id===record.id){if(key<0)client.sendKey(-key);else client.sendCommand(key)}}}
            }
            Item {
                id: clientMoveProxy
                parent: desktop
                visible: false
                x: record.x; y: record.y
                onXChanged: {
                    if(!record.fullScreen && Math.round(x)!==record.x)
                        manager.clientMovePosition(record.id,Math.round(x),record.y)
                    x=Qt.binding(function(){return record.x})
                }
                onYChanged: {
                    if(!record.fullScreen && Math.round(y)!==record.y)
                        manager.clientMovePosition(record.id,record.x,Math.round(y))
                    y=Qt.binding(function(){return record.y})
                }
            }
            MouseArea {
                x:frame.chrome?3:0;y:frame.chrome?23+frame.topExtra:0;width:record.width;height:record.height
                visible: !record.collapsed && !frame.animating && !record.active && !frame.tabOnly
                acceptedButtons:Qt.LeftButton|Qt.RightButton
                onPressed:function(mouse){
                    if(mouse.button===Qt.RightButton)manager.contextClickWindow(record.id,mapToItem(desktop,mouse.x,mouse.y))
                    else manager.activate(record.id)
                }
            }
            Rectangle {
                objectName:"resize-box-"+record.id
                visible: frame.chrome && !frame.popUp && !record.collapsed && !frame.animating && record.canResize; anchors.right: parent.right; anchors.rightMargin:4; anchors.bottom: parent.bottom; anchors.bottomMargin:4; width: 15; height: 15; color: record.active ? "#ccc" : "#ddd"
                Canvas {
                    anchors.fill:parent;visible:record.active
                    // Three short beveled diagonals, measured at 1:1 in the Finder grow box.
                    // Integer fills keep the one-pixel caps crisp at native scale.
                    onPaint:{
                        let c=getContext("2d");c.clearRect(0,0,width,height)
                        for(let i=0;i<3;++i){
                            c.fillStyle="#fff"
                            for(let j=0;j<6;++j)c.fillRect(7+2*i-j,2+2*i+j,1,1)
                            c.fillRect(8+2*i,2+2*i,1,1)
                            c.fillStyle="#aaa";c.fillRect(2+2*i,8+2*i,1,1)
                            c.fillStyle="#777"
                            for(let j=0;j<6;++j)c.fillRect(8+2*i-j,3+2*i+j,1,1)
                        }
                    }
                }
                MouseArea {anchors.fill:parent;property point start;property int startW;property int startH
                    onPressed: function(mouse) {start=mapToItem(desktop,mouse.x,mouse.y);startW=record.width;startH=record.height;manager.activate(record.id)}
                    onPositionChanged:function(mouse){if(pressed){var p=mapToItem(desktop,mouse.x,mouse.y);manager.resizeWindow(record.id,startW+p.x-start.x,startH+p.y-start.y)}}
                }
            }
            Rectangle {
                anchors.fill:parent;z:200;enabled:false;color:"transparent"
                border.color:"#202050";border.width:2
                visible:manager.desktopDropWindow===record.id
            }
        }
    }
    Item {
        id: moveOutline;objectName:"window-move-outline";z:9998
        visible:manager.windowMovePreviewVisible;enabled:false
        x:manager.windowMoveRect.x;y:manager.windowMoveRect.y
        width:manager.windowMoveRect.width;height:manager.windowMoveRect.height
        // Reference: a two-pixel checker perimeter, every other pixel inverted.
        // Four small textures sample a private in-memory snapshot; clients stay live
        // at their original coordinates and removal never alters the underlying scene.
        Repeater {
            model:moveOutline.visible ? [{x:0,y:0,w:moveOutline.width,h:2},
                {x:0,y:moveOutline.height-2,w:moveOutline.width,h:2},
                {x:0,y:2,w:2,h:Math.max(0,moveOutline.height-4)},
                {x:moveOutline.width-2,y:2,w:2,h:Math.max(0,moveOutline.height-4)}] : []
            Image {
                required property var modelData
                x:modelData.x;y:modelData.y;width:modelData.w;height:modelData.h
                cache:false;smooth:false
                source:moveOutline.visible && width>0 && height>0 ?
                       "image://window-move/"+manager.windowMoveGeneration+"/"+
                       (moveOutline.x+x)+"/"+(moveOutline.y+y)+"/"+width+"/"+height : ""
            }
        }
    }
    Repeater {
        id:menuBars
        model:desktop.menuOutputs.length
        onItemAdded:desktop.menuBarRevision++
        onItemRemoved:desktop.menuBarRevision++
        MonitorBar {
            required property int index
            output:desktop.menuOutputs[index]
        }
    }
    component MonitorBar: Rectangle {
        id: menuBar
        required property var output
        readonly property var context: desktop.contextFor(output.name)
        readonly property var entries: desktop.multipleMenuBars ? desktop.barEntriesFor(output.name,context) : desktop.barEntries
        readonly property int selectedMenu: desktop.menuBar===menuBar ? desktop.openMenu : -1
        function entryX(index) {
            const entry=barItems.itemAt(index)
            return entry ? entry.mapToItem(desktop,0,0).x : x+8
        }
        function keyboardX(){return keyboardMenu.mapToItem(desktop,0,0).x}
        objectName:output.primary ? "desktop-menu-bar" : "desktop-menu-bar-"+output.name
        z:10000
        visible:!desktop.multipleMenuBars || !context.fullscreen
        x:output.x;y:output.y;width:output.width/desktop.barScale
        scale:desktop.barScale;transformOrigin:Item.TopLeft
        // Menus and the menu bar are #dddddd, as in 9.2.2 (Lily Hewitt chose to match it, 2026-10-22).
        height: 20; color: "#ddd";enabled:!manager.shellModal
        Rectangle {x:0;y:0;width:parent.width;height:1;color:"white"}
        Rectangle {x:0;y:parent.height-2;width:parent.width;height:1;color:"#999"}
        Rectangle {x:0;y:parent.height-1;width:parent.width;height:1;color:"black"}
        Canvas {
            anchors.fill:parent;smooth:false
            // Measured eight-pixel rounded bevels, expressed as geometric gray steps.
            onWidthChanged:requestPaint()
            onPaint:{
                let c=getContext("2d");c.clearRect(0,0,width,height)
                let left=["000005ad","0005afff","005dfddd","05dfdddd","0afddddd","5fdddddd","afdddddd","dfdddddd"]
                let right=["da520000","dcb85000","dddb8500","ddddb850","dddddb82","dddddda5","ddddddb7","ddddddc8"]
                for(let y=0;y<8;++y)for(let x=0;x<8;++x){
                    let l=parseInt(left[y][x],16)*17,r=parseInt(right[y][x],16)*17
                    c.fillStyle=Qt.rgba(l/255,l/255,l/255,1);c.fillRect(x,y,1,1)
                    c.fillStyle=Qt.rgba(r/255,r/255,r/255,1);c.fillRect(width-8+x,y,1,1)
                }
                c.fillStyle="#fff";c.fillRect(0,8,1,height-10)
                c.fillStyle="#999";c.fillRect(width-1,8,1,height-10)
                c.fillStyle="#ddd";c.fillRect(0,height-2,1,1)
            }
        }
        MouseArea {anchors.fill:parent;onPressed:desktop.closeMenu()}
        Rectangle {objectName:"menu-bar-flash";anchors.fill:parent;z:300;color:"black";visible:menuFlash.running}
        Item {
            x: 8; width:parent.width-8; height:parent.height
            Repeater {
                id:barItems
                model: menuBar.entries
                delegate: Rectangle {
                    required property var modelData; required property int index
                    // Bind positions directly: a Row briefly stacks freshly rebuilt titles at
                    // x=0 before polish, allowing their hover handlers to switch an open menu.
                    x: {
                        let offset=0
                        for(let i=0;i<index;++i)offset+=menuBar.entries[i].kind==="apple" ? 29
                            : Math.ceil(menuFontMetrics.advanceWidth(menuBar.entries[i].label))+14
                        return offset
                    }
                    width: modelData.kind==="apple" ? 29 : Math.ceil(menuFontMetrics.advanceWidth(modelData.label))+14
                    height:menuBar.height-1;color:menuBar.selectedMenu===index?desktop.menuAccent:"transparent"
                    Rectangle {visible:menuBar.selectedMenu===index;x:0;y:0;width:parent.width;height:1;color:desktop.menuHighlightLight}
                    Rectangle {visible:menuBar.selectedMenu===index;x:0;y:parent.height-1;width:parent.width;height:1;color:desktop.menuHighlightDark}
                    objectName: "bar-entry-"+index
                    Text {id:label;x:6;y:Math.floor((menuBar.height-height)/2);visible:modelData.kind!=="apple" || emblem.status!==Image.Ready;text:modelData.label;textFormat:Text.PlainText;color:modelData.enabled===false?"#777":menuBar.selectedMenu===index?"white":"black";font.family:desktop.appearance.fontFamily;font.bold:desktop.menuFontBold;font.pixelSize:12}
                    Image {id:emblem;objectName:modelData.kind==="apple"?"menu-emblem":"";x:Math.floor((parent.width-width)/2);y:2;width:16;height:16;visible:modelData.kind==="apple";source:modelData.kind==="apple"?desktop.appearance.menuEmblem:"";smooth:false;fillMode:Image.PreserveAspectFit}
                    MouseArea{anchors.fill:parent;enabled:modelData.enabled!==false;hoverEnabled:true;onClicked:desktop.showMenuOn(index,menuBar.output.name);onEntered:if(!desktop.menuKeyboardMode && menuBar.selectedMenu>=0 && menuBar.selectedMenu!==index)desktop.showMenuOn(index,menuBar.output.name)}
                }
            }
        }
        Text {
            id:menuClock;objectName:"menu-bar-clock"
            anchors.right:keyboardMenu.visible?keyboardMenu.left:appDivider.left;anchors.rightMargin:7;anchors.verticalCenter:parent.verticalCenter
            visible:desktop.appearance.clock.visible!==false
            text:desktop.clockText(desktop.clockTime,desktop.appearance.clock,desktop.clockShowsDate);textFormat:Text.StyledText;font.family:desktop.appearance.fontFamily;font.bold:desktop.menuFontBold;font.pixelSize:12
            MouseArea {anchors.fill:parent;anchors.margins:-4;onClicked:{desktop.clockShowsDate=!desktop.clockShowsDate;if(desktop.clockShowsDate)clockDate.restart()}}
        }
        Rectangle {
            id:keyboardMenu;objectName:"keyboard-menu";visible:desktop.keyboardMenuShown
            anchors.right:appDivider.left;anchors.rightMargin:2;width:keyboardTitle.implicitWidth+14;height:menuBar.height-1
            color:menuBar.selectedMenu===(menuBar.entries.length+1)?desktop.menuAccent:"transparent"
            Rectangle {
                anchors.centerIn:parent;width:keyboardTitle.implicitWidth+6;height:15
                color:"transparent";border.color:menuBar.selectedMenu===(menuBar.entries.length+1)?"white":"black"
                Text {id:keyboardTitle;objectName:"keyboard-menu-title";anchors.centerIn:parent;text:desktop.keyboardShortName(manager.input.keyboard.layout)
                      textFormat:Text.PlainText;font.pixelSize:10;font.bold:true;color:parent.border.color}
            }
            MouseArea {anchors.fill:parent;hoverEnabled:true;onPressed:desktop.showMenuOn(menuBar.entries.length+1,menuBar.output.name)
                onEntered:if(menuBar.selectedMenu>=0 && menuBar.selectedMenu!==(menuBar.entries.length+1))desktop.showMenuOn(menuBar.entries.length+1,menuBar.output.name)}
        }
        // The application menu's etched strip, as in 9.2.2 (Lily Hewitt's About This Computer capture):
        // a solid white line, four grip dots, then a solid grey line through the top highlight.
        Item {
            id:appDivider;objectName:"application-menu-divider";anchors.right:appMenu.left;y:1;width:6;height:menuBar.height-2
            Rectangle {objectName:"application-menu-divider-light";x:0;y:1;width:1;height:parent.height-1;color:"white"}
            Repeater {model:4;Item {required property int index;x:2;y:3+index*3;width:2;height:2
                Rectangle {x:0;y:0;width:1;height:1;color:"#8c8c8c"}
                Rectangle {x:1;y:0;width:1;height:1;color:"#adadad"}
                Rectangle {x:0;y:1;width:1;height:1;color:"#bdbdbd"}
                Rectangle {x:1;y:1;width:1;height:1;color:"white"}}}
            Rectangle {objectName:"application-menu-divider-shadow";x:5;y:0;width:1;height:parent.height;color:"#9c9c9c"}
        }
        Rectangle {id:appMenu;objectName:"application-menu";anchors.right:parent.right;anchors.rightMargin:6;width:appTitle.implicitWidth+16;height:menuBar.height-1;color:menuBar.selectedMenu===menuBar.entries.length?desktop.menuAccent:"transparent"
            // While an application asks for attention, the title alternates about once a second
            // with that application's icon alone, as 9.2.2 does (checked in Lily Hewitt's 9.2.2 VM).
            readonly property var current:desktop.applicationsFor(menuBar.output.name,menuBar.context).find(function(a){return a.active})
            readonly property var waiting:(desktop.multipleMenuBars ? menuBar.context.applications || [] : manager.applications).find(function(a){return a.attention && !a.active})
            property bool alternate:false
            Timer {interval:1000;repeat:true;running:Boolean(appMenu.waiting);onTriggered:appMenu.alternate=!appMenu.alternate;onRunningChanged:if(!running)appMenu.alternate=false}
            Row {
                id:appTitle;anchors.centerIn:parent;spacing:5
                readonly property bool showWaiting:Boolean(appMenu.waiting) && appMenu.alternate
                MenuGlyph {objectName:"application-menu-glyph";source:(appTitle.showWaiting?appMenu.waiting:appMenu.current)?.icon || "";kind:(appTitle.showWaiting?appMenu.waiting.name:(appMenu.current?.name || (desktop.multipleMenuBars ? "Finder" : manager.activeApplication)))==="Finder"?"disk":"application";anchors.verticalCenter:parent.verticalCenter}
                Text{id:appLabel;visible:!appTitle.showWaiting;text:appMenu.current ? appMenu.current.name : (desktop.multipleMenuBars ? "Finder" : manager.activeApplication);textFormat:Text.PlainText;color:menuBar.selectedMenu===menuBar.entries.length?"white":"black";font.family:desktop.appearance.fontFamily;font.bold:desktop.menuFontBold;font.pixelSize:12;anchors.verticalCenter:parent.verticalCenter}
            }
            // Pressing opens the menu; dragging down past the open menu tears it off as the
            // Application Switcher, dropped where the button is released (9.2.2).
            MouseArea{
                objectName:"application-menu-area";anchors.fill:parent;preventStealing:true
                onPressed:{desktop.tearingSwitcher=false;desktop.showMenuOn(menuBar.entries.length,menuBar.output.name)}
                onPositionChanged:function(mouse){
                    if(!pressed || menuBar.selectedMenu!==menuBar.entries.length)return
                    let at=mapToItem(desktop,mouse.x,mouse.y)
                    desktop.tearPoint=at
                    desktop.tearingSwitcher=at.y>popup.y+popup.height+6
                }
                onReleased:{
                    if(!desktop.tearingSwitcher)return
                    desktop.tearingSwitcher=false
                    desktop.closeMenu()
                    let area=menuBar.output
                    desktop.saveSwitcher(area.name,true,Math.max(0,Math.round(desktop.tearPoint.x-area.x-158/2)),
                                                   Math.max(0,Math.round(desktop.tearPoint.y-area.y)))
                }
                onCanceled:desktop.tearingSwitcher=false
            }
        }
    }
    // A chosen menu item blinks before its command runs, as many times as General Controls says
    // (9.2.2: Off, 1, 2 or 3). The desktop keeps the count, since a menu can rebuild its rows
    // while it is open (the Control Strip's refresh as they open).
    property string blinkRow:""
    property int blinkFlashes:0
    property var blinkCommand:null
    function chooseShellEntry(name, action, id) {
        if(blinkFlashes>0)return
        const blinks=desktop.appearance.general.menuBlinks
        const output=menuOutput, context=menuContext
        const target=trackedMenuContext || (output && (action==="hide" || action==="hide-others")
            ? {window:context.window,shell:shellForOutput(output,context)} : null)
        if(!(blinks>0)){dispatchBarCommand(action,id,output,target);return}
        blinkRow=name;blinkCommand={action:action,id:id,output:output,target:target};blinkFlashes=2*blinks;menuBlink.start()
    }
    Timer {id:menuBlink;interval:45;repeat:true
        onTriggered:{
            desktop.blinkFlashes-=1
            if(desktop.blinkFlashes>0)return
            stop()
            const command=desktop.blinkCommand
            desktop.blinkRow="";desktop.blinkCommand=null
            desktop.dispatchBarCommand(command.action,command.id,command.output,command.target)
        }}
    Component {
        id: shellMenuRow
        Rectangle {
            id: row
            required property var modelData
            required property int index
            property bool submenuRow: false
            width:parent?parent.width:200;height:modelData.separator?6:16
            readonly property bool blinking:desktop.blinkFlashes>0 && desktop.blinkRow===objectName
            onLitChanged:if(!blinking)desktop.menuBalloon(row,lit)
            Component.onDestruction:desktop.hoverBalloon(row,false,"",0,0)
            readonly property bool lit:!modelData.separator && modelData.enabled!==false && (blinking ? desktop.blinkFlashes%2===1 : ((desktop.menuKeyboardMode ? (submenuRow ? desktop.navigatingSubmenu && index===desktop.submenuSelection : !desktop.navigatingSubmenu && index===desktop.menuSelection) : entryMouse.containsMouse) ||
                (!submenuRow && Boolean(modelData.children) && desktop.openSubmenu===index)))
            color:lit?desktop.menuAccent:"transparent"
            Rectangle {visible:row.lit;x:0;y:0;width:1;height:parent.height;color:desktop.menuHighlightLight}
            Rectangle {visible:row.lit;x:parent.width-1;y:0;width:1;height:parent.height;color:desktop.menuHighlightDark}
            Rectangle {visible:row.lit && index===0 && desktop.stripModule==="";x:0;y:0;width:parent.width-1;height:1;color:desktop.menuHighlightLight}
            objectName:"desktop-command-"+(modelData.name?modelData.name:modelData.action)
            // 9.2.2's line: 6 px of row, #888 then white (measured in Lily Hewitt's VM).
            Rectangle{visible:Boolean(modelData.separator);x:0;y:2;width:parent.width;height:1;color:"#888"}
            Rectangle{visible:Boolean(modelData.separator);x:0;y:3;width:parent.width;height:1;color:"white"}
            Text{visible:Boolean(modelData.checked);anchors.verticalCenter:parent.verticalCenter;x:4;text:"✓";font.pixelSize:12;color:row.lit?"white":"black"}
            // •: the one current choice of several, as 9.2.2's Monitor Resolution module marks it.
            Text{visible:Boolean(modelData.bullet);anchors.verticalCenter:parent.verticalCenter;x:4;text:"•";font.pixelSize:12;color:row.lit?"white":"black"}
            // ◆: this application asks for attention (Mac OS 9's Notification Manager mark).
            Text{visible:Boolean(modelData.marked);objectName:"attention-mark-"+(modelData.plainText||modelData.text||"");anchors.verticalCenter:parent.verticalCenter;x:4;text:"◆";font.pixelSize:10;color:row.lit?"white":"black"}
            // A label's colour swatch (File ▸ Label).
            Rectangle {visible:Boolean(modelData.swatch);x:17;width:12;height:12;anchors.verticalCenter:parent.verticalCenter
                color:modelData.swatch?modelData.swatch:"transparent";border.color:"#222"}
            MenuGlyph {objectName:"menu-glyph-"+(modelData.plainText||modelData.text||"");visible:Boolean(modelData.glyph);x:17;anchors.verticalCenter:parent.verticalCenter;source:modelData.icon || "";kind:modelData.glyph?modelData.glyph:"application"}
            Text{visible:!modelData.separator;anchors.verticalCenter:parent.verticalCenter;x:modelData.glyph || modelData.swatch?39:20;width:parent.width-x-20;elide:Text.ElideRight
                text:modelData.text?modelData.text:"";textFormat:Text.PlainText;color:modelData.enabled===false?"#777":row.lit?"white":"black";font.family:desktop.appearance.fontFamily;font.bold:desktop.menuFontBold;font.pixelSize:12;font.italic:Boolean(modelData.heading)}
            // A submenu's triangle, 6 by 11 px and 6 px from the edge, in the text's colour (grey when off), as 9.2.2's.
            Item {
                visible:Boolean(modelData.children);objectName:"menu-submenu-arrow";x:parent.width-12;y:1;width:6;height:11
                Repeater {model:11
                    Rectangle {required property int index;x:0;y:index;height:1;width:6-Math.abs(5-index)
                               color:row.modelData.enabled===false?"#777":row.lit?"white":"black"}}
            }
            // A Wi-Fi network: its lock (secured) and four signal bars, at the right.
            Row {visible:Boolean(modelData.bars);objectName:"menu-signal-"+(modelData.text?modelData.text:"");anchors.right:parent.right;anchors.rightMargin:10
                anchors.verticalCenter:parent.verticalCenter;spacing:6
                Item {width:9;height:11;anchors.bottom:parent.bottom;visible:Boolean(modelData.secure)
                    Rectangle {x:1.5;y:0;width:6;height:7;radius:3;color:"transparent";border.width:1.5;border.color:row.lit?"white":"black"}
                    Rectangle {x:0;y:4.5;width:9;height:6.5;color:row.lit?"white":"black"}}
                Item {width:15;height:12;anchors.bottom:parent.bottom
                    readonly property int bars:row.modelData.bars||0
                    readonly property color on:row.lit?"white":"black"
                    readonly property color off:row.lit?"#9999cc":"#aaa"
                    Rectangle {x:0;y:9;width:3;height:3;color:parent.bars>=1?parent.on:parent.off}
                    Rectangle {x:4;y:6;width:3;height:6;color:parent.bars>=2?parent.on:parent.off}
                    Rectangle {x:8;y:3;width:3;height:9;color:parent.bars>=3?parent.on:parent.off}
                    Rectangle {x:12;y:0;width:3;height:12;color:parent.bars>=4?parent.on:parent.off}}}
            // The key in 9.2.2's column: the ⌘ always at the same place, the key after it.
            readonly property var keyParts:desktop.menuKeyParts(modelData.key?modelData.key:"")
            readonly property real keyX:width-desktop.menuKeyColumn+menuFontMetrics.advanceWidth("⌘")
            readonly property color keyColor:modelData.enabled===false?"#777":row.lit?"white":"black"
            Row {
                visible:Boolean(modelData.key);objectName:"menu-key-"+(modelData.text?modelData.text:"");x:row.keyX-width;height:parent.height
                // The whole key, for tests and accessibility.
                readonly property string key:modelData.key?modelData.key:""
                Repeater {
                    model:row.keyParts.modifiers.split("")
                    delegate:Item {
                        required property string modelData
                        width:modelData==="⇧" ? 14 : modifier.implicitWidth;height:parent.height
                        Text {id:modifier;visible:parent.modelData!=="⇧";anchors.verticalCenter:parent.verticalCenter;text:parent.modelData
                              textFormat:Text.PlainText;font.family:desktop.appearance.fontFamily;font.bold:desktop.menuFontBold;font.pixelSize:12;color:row.keyColor}
                        Item {visible:parent.modelData==="⇧";y:2;width:12;height:9
                            Repeater {model:desktop.menuShiftGlyph
                                Rectangle {required property var modelData;x:modelData[0];y:modelData[1];width:1;height:1;color:row.keyColor;opacity:modelData[2]}}}
                    }
                }
            }
            Text{visible:Boolean(modelData.key);x:row.keyX;anchors.verticalCenter:parent.verticalCenter
                text:row.keyParts.key;textFormat:Text.PlainText;font.family:desktop.appearance.fontFamily;font.bold:desktop.menuFontBold;font.pixelSize:12;color:modelData.enabled===false?"#777":row.lit?"white":"black"}
            MouseArea{id:entryMouse;anchors.fill:parent;enabled:!modelData.separator && modelData.enabled!==false;hoverEnabled:true
                onEntered:if(!desktop.menuKeyboardMode && !row.submenuRow && !(desktop.stripModule!=="" && Date.now()-desktop.stripMenuOpenedAt<300)){if(modelData.children)desktop.openShellSubmenu(index,modelData.children,row.mapToItem(desktop,0,0).y);else desktop.openSubmenu=-1}
                onPositionChanged:if(!row.submenuRow && modelData.children && desktop.openSubmenu!==index && desktop.stripModule!=="" &&
                                     Date.now()-desktop.stripMenuOpenedAt>=300)desktop.openShellSubmenu(index,modelData.children,row.mapToItem(desktop,0,0).y)
                onClicked:if(modelData.children)desktop.openShellSubmenu(index,modelData.children,row.mapToItem(desktop,0,0).y);else desktop.chooseShellEntry(row.objectName,modelData.action,modelData.id)}
        }
    }
    Rectangle {visible:popup.visible;z:10000.5;x:popup.x+desktop.barScale;y:popup.y+2*desktop.barScale;width:popup.width;height:popup.height-1;color:"#222"
        scale:desktop.barScale;transformOrigin:Item.TopLeft}
    Rectangle {
        id: popup; objectName: "desktop-menu-popup"; z: 10001; visible:desktop.openMenu>=0 && desktop.exportedRoot<0
        scale:desktop.barScale;transformOrigin:Item.TopLeft
        x:Math.max(menuArea.x,Math.min(desktop.openMenu===desktop.barEntries.length?desktop.barRight-(width+2)*desktop.barScale
              :desktop.openMenu===desktop.keyboardMenuIndex?(desktop.menuBar ? desktop.menuBar.keyboardX() : menuArea.x):desktop.menuX(desktop.openMenu),desktop.barRight-width*desktop.barScale))
        y:desktop.barBottom
        width:desktop.shellMenuWidth(desktop.openMenu>=0 ? desktop.shellMenuEntries(desktop.openMenu) : [],false);height:items.height+2;color:"#ddd";border.color:"black"
        Rectangle {x:1;y:1;width:parent.width-3;height:1;color:"white"}
        Rectangle {x:1;y:2;width:1;height:parent.height-4;color:"white"}
        Rectangle {x:parent.width-2;y:2;width:1;height:parent.height-3;color:"#999"}
        Rectangle {x:2;y:parent.height-2;width:parent.width-4;height:1;color:"#999"}
        Column {
            id:items;x:1;y:1;width:parent.width-2
            Repeater {model:desktop.openMenu>=0 && desktop.exportedRoot<0 ? desktop.shellMenuEntries(desktop.openMenu) : [];delegate:shellMenuRow}
        }
    }
    Rectangle {visible:submenu.visible;z:10001.5;x:submenu.x+desktop.barScale;y:submenu.y+2*desktop.barScale;width:submenu.width;height:submenu.height-1;color:"#222"
        scale:desktop.barScale;transformOrigin:Item.TopLeft}
    Rectangle {
        id: submenu; objectName:"desktop-submenu"; z: 10002; visible:owner.visible && desktop.openSubmenu>=0
        // Beside the menu it belongs to: the menu bar's, or a Control Strip module's.
        readonly property Item owner: desktop.stripModule!=="" ? stripMenu : popup
        scale:desktop.barScale;transformOrigin:Item.TopLeft
        x:owner.x+(owner.width+width-4)*desktop.barScale<=desktop.barRight?owner.x+(owner.width-4)*desktop.barScale
            :Math.max(menuArea.x,owner.x-(width-4)*desktop.barScale)
        y:Math.max(desktop.barBottom+desktop.barScale,Math.min(desktop.submenuY-desktop.barScale,
            menuArea.y+menuArea.height-(height+2)*desktop.barScale))
        width:desktop.shellMenuWidth(desktop.submenuEntries,false);height:subitems.height+2;color:"#ddd";border.color:"black"
        Rectangle {x:1;y:1;width:parent.width-3;height:1;color:"white"}
        Rectangle {x:1;y:2;width:1;height:parent.height-4;color:"white"}
        Rectangle {x:parent.width-2;y:2;width:1;height:parent.height-3;color:"#999"}
        Rectangle {x:2;y:parent.height-2;width:parent.width-4;height:1;color:"#999"}
        Column {
            id:subitems;x:1;y:1;width:parent.width-2
            Repeater {model:desktop.openSubmenu>=0 ? desktop.submenuEntries : [];delegate:shellMenuRow
                onItemAdded:function(index,item){item.submenuRow=true}}
        }
    }
    Rectangle {visible:stripMenu.visible;z:10000.5;x:stripMenu.x+3*desktop.barScale;y:stripMenu.y+3*desktop.barScale;width:stripMenu.width;height:stripMenu.height;color:"#50000000"
        scale:desktop.barScale;transformOrigin:Item.TopLeft}
    Rectangle {
        id: stripMenu; objectName:"control-strip-menu"; z: 10001; visible:desktop.stripModule!==""
        // The rows, rebuilt only when they change: the entries read every module's live state
        // (Quick Controls, hhd, Wi-Fi), and a rebuild that changed nothing lost a click on its way.
        readonly property var live:desktop.stripModule!=="" ? desktop.stripMenuEntries(desktop.stripModule) : []
        property var entries:[]
        onLiveChanged:if(JSON.stringify(live)!==JSON.stringify(entries))entries=live
        Component.onCompleted:entries=live
        width:220;height:stripItems.height+6;color:"#ddd";border.color:"#222"
        // Measured in 9.2.2: the menu's left edge 1 px left of the module, its bottom edge over the
        // strip's top line and the module's top 2 px (docs/fidelity/control-strip.md).
        scale:desktop.barScale;transformOrigin:Item.TopLeft
        readonly property real shownHeight:height*desktop.barScale
        readonly property real barEnd:manager.primaryDisplayRect.y+manager.menuBarHeight
        x:Math.max(manager.primaryDisplayRect.x,Math.min(desktop.stripAnchor.x-desktop.barScale,manager.primaryDisplayRect.x+manager.primaryDisplayRect.width-width*desktop.barScale))
        // Above the module (V922 E12), or below it when the strip sits under the menu bar.
        y:desktop.stripAnchor.y+2*desktop.barScale-shownHeight>=barEnd?desktop.stripAnchor.y+2*desktop.barScale-shownHeight
          :desktop.stripAnchor.y+desktop.stripAnchor.height-2*desktop.barScale+shownHeight<=manager.primaryDisplayRect.y+manager.primaryDisplayRect.height
            ?desktop.stripAnchor.y+desktop.stripAnchor.height-2*desktop.barScale
          :Math.max(barEnd,manager.primaryDisplayRect.y+manager.primaryDisplayRect.height-shownHeight)
        Column {
            id:stripItems;x:3;y:3;width:parent.width-6
            Repeater {model:stripMenu.entries;delegate:shellMenuRow}
        }
    }
    Rectangle {
        z:5000;x:12;y:desktop.height-height-12;width:operationLabel.implicitWidth+20;height:30
        visible:desktopFiles.busy;color:"#ddd";border.color:"#333"
        Text {id:operationLabel;anchors.centerIn:parent;text:desktopFiles.operationStatus;textFormat:Text.PlainText;font.pixelSize:12}
    }
    ApplicationBrowser {
        id:applicationBrowser
        property string placementOutput:""
        sessionManager:manager
        catalog:manager.applicationCatalog
        placementRect:desktop.placementForOutput(placementOutput)
    }
    ScreenshotDialog {id:screenshotDialog;sessionManager:manager;tool:manager.screenshots}
    // Command-Shift-4's crosshair over the whole desktop. Escape, another button or a click without
    // a drag copies nothing.
    Item {
        id:screenshotArea;objectName:"screenshot-area";anchors.fill:parent;z:100000;visible:false
        property point start:Qt.point(0,0)
        property point end:Qt.point(0,0)
        property bool dragging:false
        property var token:0
        // What had the keyboard (an application's surface, a note, the desktop) gets it back.
        property Item returnFocus:null
        function clamp(x,y){return Qt.point(Math.max(0,Math.min(width,x)),Math.max(0,Math.min(height,y)))}
        function begin(){dragging=false;returnFocus=desktop.Window.activeFocusItem;token=manager.beginShellModal();visible=true;forceActiveFocus()}
        function finish(copy){
            visible=false;dragging=false
            if(token){manager.endShellModal(token);token=0}
            // Round both corners, then subtract: rounding the size separately could reach a pixel
            // past the picture at a fractional scale, and the copy would silently not happen (Rocky).
            const ratio=manager.screenshots.imageSize.width/Math.max(1,width)
            const x=Math.round(Math.min(start.x,end.x)*ratio), y=Math.round(Math.min(start.y,end.y)*ratio)
            const w=Math.round(Math.max(start.x,end.x)*ratio)-x, h=Math.round(Math.max(start.y,end.y)*ratio)-y
            if(copy && w>0 && h>0 && manager.screenshots.select(x,y,w,h) && !manager.screenshots.copy())
                statusMessage=manager.screenshots.error
            manager.screenshots.discard()
            if(returnFocus && returnFocus.visible)returnFocus.forceActiveFocus()
            else desktop.forceActiveFocus()
            returnFocus=null
        }
        Keys.onPressed:function(event){event.accepted=true;if(event.key===Qt.Key_Escape)finish(false)}
        MouseArea {
            anchors.fill:parent;cursorShape:Qt.CrossCursor;acceptedButtons:Qt.AllButtons
            onPressed:function(mouse){
                if(mouse.button!==Qt.LeftButton){screenshotArea.finish(false);return}
                screenshotArea.start=screenshotArea.clamp(mouse.x,mouse.y);screenshotArea.end=screenshotArea.start
                screenshotArea.dragging=true
            }
            onPositionChanged:function(mouse){if(screenshotArea.dragging)screenshotArea.end=screenshotArea.clamp(mouse.x,mouse.y)}
            onReleased:function(mouse){
                if(!screenshotArea.dragging)return
                screenshotArea.end=screenshotArea.clamp(mouse.x,mouse.y)
                screenshotArea.finish(true)
            }
        }
        Rectangle {
            visible:screenshotArea.dragging
            x:Math.min(screenshotArea.start.x,screenshotArea.end.x);y:Math.min(screenshotArea.start.y,screenshotArea.end.y)
            width:Math.abs(screenshotArea.end.x-screenshotArea.start.x);height:Math.abs(screenshotArea.end.y-screenshotArea.start.y)
            color:"transparent";border.color:"black";border.width:1
            Rectangle {anchors.fill:parent;anchors.margins:1;color:"transparent";border.color:"white"}
        }
    }
    // Every control panel in one modeless window (Apple menu ▸ Control Panels). The Control Strip
    // stays for quick changes; its "Open …" items open this window at that panel.
    // In front it is above every application window; behind, it sits below them, above the icons.
    // It belongs to the desktop (the Finder): bringing it forward makes the desktop the active
    // application, so the manager hands it the keyboard (onFocusDesktop) and not an application.
    // Sticky Notes (StickyNotes, StickyNote.qml): a new note cascades from the primary display's
    // upper middle and comes forward with the keyboard, ready for typing.
    function newStickyNote() {
        let area=manager.primaryDisplayRect, step=(manager.stickies.count%8)*24
        let id=manager.stickies.create(area.x+Math.round(area.width/2)-110+step,area.y+60+step,"yellow")
        if(id)Qt.callLater(function(){let n=stickyNote(id);if(n){n.bringForward();n.forceActiveFocus()}})
    }
    function stickyNote(id) {
        for(let i=0;i<stickyRepeater.count;++i){let n=stickyRepeater.itemAt(i);if(n && n.noteId===id)return n}
        return null
    }
    Repeater {
        id:stickyRepeater
        model:manager.stickies
        delegate:StickyNote {
            id:stickyItem
            notes:manager.stickies
            visible:!manager.stickies.hidden
            // In front: above every application window and the Control Panels behind it. Kept in
            // front: above applications even behind. Otherwise below them, above the icons.
            z:front?3995+noteOrder*0.001:noteFloating?3000+noteOrder*0.001:0.6+noteOrder*0.001
            onRaised:desktop.bringShellWindowForward(stickyItem)
            onNewNoteRequested:desktop.newStickyNote()
            onDeleteRequested:function(id,empty){
                // Removing the row destroys this note: give the keyboard back first, remove after.
                if(empty){desktop.forceActiveFocus();Qt.callLater(function(){manager.stickies.remove(id)});return}
                deleteStickyDialog.noteId=id;deleteStickyDialog.open()
            }
        }
    }
    // Deleting a note with text asks first; Cancel is the default (Return keeps the note).
    ShellDialog {
        id:deleteStickyDialog;objectName:"sticky-delete-dialog";sessionManager:manager;width:400;title:"Stickies"
        alertSound:true
        cancelIsDefault:true
        property int noteId:0
        standardButtons:Dialog.Ok | Dialog.Cancel
        contentItem:Text {text:"Delete this note? Its text will be lost.";textFormat:Text.PlainText;wrapMode:Text.WordWrap;font.pixelSize:12}
        onAccepted:{manager.stickies.remove(noteId);noteId=0}
        onRejected:{let n=desktop.stickyNote(noteId);noteId=0;if(n)n.forceActiveFocus()}
    }
    // Opened from an application, closing it goes back to that application, as when a Mac OS 9
    // control panel quit; unless something else was brought forward in between.
    // The desktop-owned window that had the keyboard last (ShellWindowFocus): Control Panels or a note.
    property var frontShellWindow:null
    property bool tearingSwitcher:false
    property point tearPoint
    // The desk accessory in front, when it takes the Edit menu's commands (editCommands, edit()).
    function editAccessory() {
        let w=frontShellWindow
        return w && w.visible && w.front && w.editCommands!==undefined ? w : null
    }
    property var controlPanelsReturnTo:0
    // A desktop-owned window waiting for an alert or the Applications browser to finish.
    property var shellWindowPending:null
    // A password box (the polkit agent's window: manager.authenticationLayer) asked for by the
    // desktop-owned window in front, as when Fingerprints adds a finger or Software Update installs.
    // That window waits directly beneath the box, above other applications, and comes forward again
    // when the box closes, unless another application was brought forward meanwhile. It used to
    // drop behind every application (Lily Hewitt, 2026-11-11: "the fingerprint window hides behind
    // everything else").
    property var passwordBoxReturnWindow:null
    property var shellWindowBeforePasswordBox:null
    // Control Panels' own return (controlPanelsReturnTo), kept across the box.
    property var passwordBoxControlPanelsReturnTo:0
    function belowPasswordBox(window,z) {
        return window===passwordBoxReturnWindow && manager.authenticationLayer>0 ? manager.authenticationLayer-0.5 : z
    }
    Connections {target:manager;function onContextChanged(){
        if(manager.authenticationLayer>0){
            // The box's window registers before it takes the keyboard: the window that asked is
            // still the one in front here.
            if(!desktop.passwordBoxReturnWindow){
                let w=desktop.currentShellWindow()||desktop.shellWindowBeforePasswordBox
                if(w && w.visible){
                    desktop.passwordBoxControlPanelsReturnTo=w===controlPanels?desktop.controlPanelsReturnTo:0
                    desktop.passwordBoxReturnWindow=w
                }
            } else if(!manager.desktopActive && !manager.applications.some(function(a){
                    return a.active && a.id===manager.authenticationApplication}))
                desktop.passwordBoxReturnWindow=null
            return
        }
        let w=desktop.passwordBoxReturnWindow
        if(w){
            desktop.passwordBoxReturnWindow=null
            let returnTo=desktop.passwordBoxControlPanelsReturnTo
            if(w.visible)Qt.callLater(function(){
                desktop.bringShellWindowForward(w)
                if(w===controlPanels)desktop.controlPanelsReturnTo=returnTo
            })
        }
        desktop.shellWindowBeforePasswordBox=desktop.currentShellWindow()
    }}
    function bringShellWindowForward(window) {
        // An alert or the Applications browser still has the input: come forward after it.
        if(manager.shellModal){shellWindowPending=window;return}
        shellWindowPending=null
        if(window===controlPanels && !manager.desktopActive){let a=manager.applications.find(function(x){return x.active});controlPanelsReturnTo=a?a.id:0}
        if(multipleMenuBars) {
            const output=manager.screenAt(Qt.rect(window.x,window.y,window.width,window.height))
            if(!manager.activateDesktopOn(output))return
            shellSelections=Object.assign({},shellSelections,{[output]:window})
        } else manager.activateDesktop()
        if(window.visible)window.forceActiveFocus()
    }
    function shellWindowChangedOutput(window,from,to) {
        if(!multipleMenuBars || !from || !to || shellSelections[from]!==window)return
        const selected=Object.assign({},shellSelections)
        delete selected[from]
        if(window===frontShellWindow && window.front && manager.desktopActive && manager.activateDesktopOn(to)) {
            selected[to]=window
            window.forceActiveFocus()
        }
        shellSelections=selected
    }
    Connections {target:manager;function onContextChanged(){
        let w=desktop.shellWindowPending
        if(w && !manager.shellModal)Qt.callLater(function(){desktop.bringShellWindowForward(w)})
    }}
    property var aboutReturnTo:0
    property var aboutReturnWindow:null
    AboutComputerWindow {
        id:aboutComputer
        sessionManager:manager
        z:front?3991:desktop.belowPasswordBox(aboutComputer,0.76)
        x:manager.primaryDisplayRect.x+Math.max(8,Math.round((manager.primaryDisplayRect.width-width)/2))
        y:manager.primaryDisplayRect.y+Math.max(30,Math.round((manager.primaryDisplayRect.height-height)/4))
        onRaised:{
            if(!manager.desktopActive){let a=manager.applications.find(function(a){return a.active});desktop.aboutReturnTo=a?a.id:0}
            let previous=desktop.frontShellWindow
            if(previous && previous!==aboutComputer && previous.visible)desktop.aboutReturnWindow=previous
            desktop.bringShellWindowForward(aboutComputer)
        }
        onFrontChanged:if(!front && visible){desktop.aboutReturnTo=0;desktop.aboutReturnWindow=null}
        onClosed:{
            let id=desktop.aboutReturnTo, previous=desktop.aboutReturnWindow
            desktop.aboutReturnTo=0;desktop.aboutReturnWindow=null
            if(desktop.shellWindowPending===aboutComputer)desktop.shellWindowPending=null
            if(id && manager.desktopActive && manager.applications.some(function(a){return a.id===id && !a.hidden}))manager.activateApplication(id)
            else if(previous && previous.visible)desktop.bringShellWindowForward(previous)
            else desktop.forceActiveFocus()
        }
    }
    property var calculatorReturnTo:0
    property var calculatorReturnWindow:null
    CalculatorWindow {
        id:calculator
        z:front?3992:desktop.belowPasswordBox(calculator,0.77)
        x:manager.primaryDisplayRect.x+Math.max(8,Math.round((manager.primaryDisplayRect.width-width)/2))
        y:manager.primaryDisplayRect.y+Math.max(30,Math.round((manager.primaryDisplayRect.height-height)/4))
        onRaised:{
            if(!manager.desktopActive){let a=manager.applications.find(function(a){return a.active});desktop.calculatorReturnTo=a?a.id:0}
            let previous=desktop.frontShellWindow
            if(previous && previous!==calculator && previous.visible)desktop.calculatorReturnWindow=previous
            desktop.bringShellWindowForward(calculator)
        }
        onFrontChanged:if(!front && visible){desktop.calculatorReturnTo=0;desktop.calculatorReturnWindow=null}
        onCopyRequested:function(text){if(manager.clipboard)manager.clipboard.copyText(text)}
        onClosed:{
            let id=desktop.calculatorReturnTo, previous=desktop.calculatorReturnWindow
            desktop.calculatorReturnTo=0;desktop.calculatorReturnWindow=null
            if(desktop.shellWindowPending===calculator)desktop.shellWindowPending=null
            if(id && manager.desktopActive && manager.applications.some(function(a){return a.id===id && !a.hidden}))manager.activateApplication(id)
            else if(previous && previous.visible)desktop.bringShellWindowForward(previous)
            else desktop.forceActiveFocus()
        }
    }
    // Platinum Asset Importer: the user's own Mac OS 9 sounds, icons, cursors and pictures.
    AssetImporterWindow {
        id:assetImporter
        service:manager.assetImporter
        z:front?3991.5:desktop.belowPasswordBox(assetImporter,0.765)
        x:manager.primaryDisplayRect.x+Math.max(8,Math.round((manager.primaryDisplayRect.width-width)/2))
        y:manager.primaryDisplayRect.y+Math.max(30,Math.round((manager.primaryDisplayRect.height-height)/4))
        onRaised:desktop.bringShellWindowForward(assetImporter)
        onClosed:{
            if(desktop.shellWindowPending===assetImporter)desktop.shellWindowPending=null
            desktop.forceActiveFocus()
        }
    }
    // Software Update: checks for, downloads and installs Platinum Dreams releases on request.
    SoftwareUpdateWindow {
        id:softwareUpdate
        service:manager.softwareUpdate
        // An automatic check (weekly, or the one after installing) found a newer release: show it,
        // without taking the keyboard from whatever the user is typing in. Nothing installs by itself.
        Connections {target:softwareUpdate.service;function onUpdateFound(){if(!softwareUpdate.visible)softwareUpdate.visible=true}}
        z:front?3991.4:desktop.belowPasswordBox(softwareUpdate,0.764)
        x:manager.primaryDisplayRect.x+Math.max(8,Math.round((manager.primaryDisplayRect.width-width)/2))
        y:manager.primaryDisplayRect.y+Math.max(30,Math.round((manager.primaryDisplayRect.height-height)/4))
        onRaised:desktop.bringShellWindowForward(softwareUpdate)
        onClosed:{
            if(desktop.shellWindowPending===softwareUpdate)desktop.shellWindowPending=null
            desktop.forceActiveFocus()
        }
    }
    // Control Panel (System 6), kept open beside the applications as long as the user likes.
    property var classicPanelReturnTo:0
    property var classicPanelReturnWindow:null
    ClassicControlPanelWindow {
        id:classicControlPanel
        appearance:desktop.appearance;input:manager.input;controls:manager.systemControls
        z:front?3995:desktop.belowPasswordBox(classicControlPanel,0.795)
        x:manager.primaryDisplayRect.x+Math.max(8,Math.round((manager.primaryDisplayRect.width-width)/2))
        y:manager.primaryDisplayRect.y+Math.max(30,Math.round((manager.primaryDisplayRect.height-height)/4))
        onOpenPanel:function(action){desktop.dispatchShellCommand(action,0)}
        onRaised:{
            if(!manager.desktopActive){let a=manager.applications.find(function(a){return a.active});desktop.classicPanelReturnTo=a?a.id:0}
            let previous=desktop.frontShellWindow
            if(previous && previous!==classicControlPanel && previous.visible)desktop.classicPanelReturnWindow=previous
            desktop.bringShellWindowForward(classicControlPanel)
        }
        onFrontChanged:if(!front && visible){desktop.classicPanelReturnTo=0;desktop.classicPanelReturnWindow=null}
        onClosed:{
            let id=desktop.classicPanelReturnTo, previous=desktop.classicPanelReturnWindow
            desktop.classicPanelReturnTo=0;desktop.classicPanelReturnWindow=null
            if(desktop.shellWindowPending===classicControlPanel)desktop.shellWindowPending=null
            if(id && manager.desktopActive && manager.applications.some(function(a){return a.id===id && !a.hidden}))manager.activateApplication(id)
            else if(previous && previous.visible)desktop.bringShellWindowForward(previous)
            else desktop.forceActiveFocus()
        }
    }
    property var notePadReturnTo:0
    property var notePadReturnWindow:null
    NotePadWindow {
        id:notePadWindow
        store:manager.notePad
        z:front?3993:desktop.belowPasswordBox(notePadWindow,0.78)
        x:manager.primaryDisplayRect.x+Math.max(8,Math.round((manager.primaryDisplayRect.width-width)/2))
        y:manager.primaryDisplayRect.y+Math.max(30,Math.round((manager.primaryDisplayRect.height-height)/4))
        onRaised:{
            if(!manager.desktopActive){let a=manager.applications.find(function(a){return a.active});desktop.notePadReturnTo=a?a.id:0}
            let previous=desktop.frontShellWindow
            if(previous && previous!==notePadWindow && previous.visible)desktop.notePadReturnWindow=previous
            desktop.bringShellWindowForward(notePadWindow)
        }
        onFrontChanged:if(!front && visible){desktop.notePadReturnTo=0;desktop.notePadReturnWindow=null}
        onClosed:{
            let id=desktop.notePadReturnTo, previous=desktop.notePadReturnWindow
            desktop.notePadReturnTo=0;desktop.notePadReturnWindow=null
            if(desktop.shellWindowPending===notePadWindow)desktop.shellWindowPending=null
            if(id && manager.desktopActive && manager.applications.some(function(a){return a.id===id && !a.hidden}))manager.activateApplication(id)
            else if(previous && previous.visible)desktop.bringShellWindowForward(previous)
            else desktop.forceActiveFocus()
        }
    }
    property var keyCapsReturnTo:0
    property var keyCapsReturnWindow:null
    KeyCapsWindow {
        id:keyCapsWindow
        caps:manager.keyCaps
        z:front?3993.5:desktop.belowPasswordBox(keyCapsWindow,0.785)
        x:manager.primaryDisplayRect.x+Math.max(8,Math.round((manager.primaryDisplayRect.width-width)/2))
        y:manager.primaryDisplayRect.y+Math.max(30,Math.round((manager.primaryDisplayRect.height-height)/4))
        onRaised:{
            if(!manager.desktopActive){let a=manager.applications.find(function(a){return a.active});desktop.keyCapsReturnTo=a?a.id:0}
            let previous=desktop.frontShellWindow
            if(previous && previous!==keyCapsWindow && previous.visible)desktop.keyCapsReturnWindow=previous
            desktop.bringShellWindowForward(keyCapsWindow)
        }
        onFrontChanged:if(!front && visible){desktop.keyCapsReturnTo=0;desktop.keyCapsReturnWindow=null}
        onClosed:{
            let id=desktop.keyCapsReturnTo, previous=desktop.keyCapsReturnWindow
            desktop.keyCapsReturnTo=0;desktop.keyCapsReturnWindow=null
            if(desktop.shellWindowPending===keyCapsWindow)desktop.shellWindowPending=null
            if(id && manager.desktopActive && manager.applications.some(function(a){return a.id===id && !a.hidden}))manager.activateApplication(id)
            else if(previous && previous.visible)desktop.bringShellWindowForward(previous)
            else desktop.forceActiveFocus()
        }
    }
    property var profilerReturnWindow:null
    SystemProfilerWindow {
        id:systemProfilerWindow
        source:manager.systemProfile
        memory:manager.memoryInfo
        z:front?3994:desktop.belowPasswordBox(systemProfilerWindow,0.79)
        x:manager.primaryDisplayRect.x+Math.max(8,Math.round((manager.primaryDisplayRect.width-width)/2))
        y:manager.primaryDisplayRect.y+Math.max(30,Math.round((manager.primaryDisplayRect.height-height)/5))
        onRaised:{
            let previous=desktop.frontShellWindow
            if(previous && previous!==systemProfilerWindow && previous.visible)desktop.profilerReturnWindow=previous
            desktop.bringShellWindowForward(systemProfilerWindow)
        }
        onFrontChanged:if(!front && visible)desktop.profilerReturnWindow=null
        onClosed:{
            let previous=desktop.profilerReturnWindow
            desktop.profilerReturnWindow=null
            if(desktop.shellWindowPending===systemProfilerWindow)desktop.shellWindowPending=null
            if(previous && previous.visible)desktop.bringShellWindowForward(previous)
            else desktop.forceActiveFocus()
        }
    }
    property var launcherReturnWindow:null
    LauncherWindow {
        id:launcherWindow
        property string placementOutput:""
        readonly property rect launchArea:desktop.placementForOutput(placementOutput)
        function launchX() { return launchArea.x+Math.max(8,Math.round((launchArea.width-width)/2)) }
        function launchY() { return launchArea.y+Math.max(30,launchArea.height-height-60) }
        function openOnOutput(output) {
            if(desktop.multipleMenuBars && output!==manager.screenAt(Qt.rect(x,y,width,height))) {
                placementOutput=output
                x=Qt.binding(launchX)
                y=Qt.binding(launchY)
            }
            open()
        }
        source:manager
        z:front?3994:desktop.belowPasswordBox(launcherWindow,0.79)
        x:launchX()
        y:launchY()
        onRaised:{
            let previous=desktop.frontShellWindow
            if(previous && previous!==launcherWindow && previous.visible)desktop.launcherReturnWindow=previous
            desktop.bringShellWindowForward(launcherWindow)
        }
        onFrontChanged:if(!front && visible)desktop.launcherReturnWindow=null
        onClosed:{
            let previous=desktop.launcherReturnWindow
            desktop.launcherReturnWindow=null
            if(desktop.shellWindowPending===launcherWindow)desktop.shellWindowPending=null
            if(previous && previous.visible)desktop.bringShellWindowForward(previous)
            else desktop.forceActiveFocus()
        }
    }
    property var sherlockReturnWindow:null
    SherlockWindow {
        id:sherlockWindow
        search:manager.fileSearch
        z:front?3994:desktop.belowPasswordBox(sherlockWindow,0.79)
        x:manager.primaryDisplayRect.x+Math.max(8,Math.round((manager.primaryDisplayRect.width-width)/2))
        y:manager.primaryDisplayRect.y+Math.max(30,Math.round((manager.primaryDisplayRect.height-height)/5))
        onRaised:{
            let previous=desktop.frontShellWindow
            if(previous && previous!==sherlockWindow && previous.visible)desktop.sherlockReturnWindow=previous
            desktop.bringShellWindowForward(sherlockWindow)
        }
        onFrontChanged:if(!front && visible)desktop.sherlockReturnWindow=null
        onClosed:{
            let previous=desktop.sherlockReturnWindow
            desktop.sherlockReturnWindow=null
            if(manager.fileSearch)manager.fileSearch.cancel()
            if(desktop.shellWindowPending===sherlockWindow)desktop.shellWindowPending=null
            if(previous && previous.visible)desktop.bringShellWindowForward(previous)
            else desktop.forceActiveFocus()
        }
    }
    property var scrapbookReturnTo:0
    property var scrapbookReturnWindow:null
    ScrapbookWindow {
        id:scrapbookWindow
        store:manager.scrapbook
        clipboard:manager.clipboard
        z:front?3994:desktop.belowPasswordBox(scrapbookWindow,0.79)
        x:manager.primaryDisplayRect.x+Math.max(8,Math.round((manager.primaryDisplayRect.width-width)/2))
        y:manager.primaryDisplayRect.y+Math.max(30,Math.round((manager.primaryDisplayRect.height-height)/4))
        onRaised:{
            if(!manager.desktopActive){let a=manager.applications.find(function(a){return a.active});desktop.scrapbookReturnTo=a?a.id:0}
            let previous=desktop.frontShellWindow
            if(previous && previous!==scrapbookWindow && previous.visible)desktop.scrapbookReturnWindow=previous
            desktop.bringShellWindowForward(scrapbookWindow)
        }
        onFrontChanged:if(!front && visible){desktop.scrapbookReturnTo=0;desktop.scrapbookReturnWindow=null}
        onClosed:{
            let id=desktop.scrapbookReturnTo, previous=desktop.scrapbookReturnWindow
            desktop.scrapbookReturnTo=0;desktop.scrapbookReturnWindow=null
            if(desktop.shellWindowPending===scrapbookWindow)desktop.shellWindowPending=null
            if(id && manager.desktopActive && manager.applications.some(function(a){return a.id===id && !a.hidden}))manager.activateApplication(id)
            else if(previous && previous.visible)desktop.bringShellWindowForward(previous)
            else desktop.forceActiveFocus()
        }
    }
    ControlPanelsWindow {
        id:controlPanels;z:front?3990:desktop.belowPasswordBox(controlPanels,0.75)
        personalFolder:manager.personalAssets;personalIcons:manager.personalControlPanelIcons
        onRaised:desktop.bringShellWindowForward(controlPanels)
        onFrontChanged:if(!front && visible)desktop.controlPanelsReturnTo=0
        onClosed:{
            let id=desktop.controlPanelsReturnTo
            desktop.controlPanelsReturnTo=0;if(desktop.shellWindowPending===controlPanels)desktop.shellWindowPending=null
            if(id && manager.desktopActive && manager.applications.some(function(a){return a.id===id && !a.hidden}))manager.activateApplication(id)
        }
        x:manager.primaryDisplayRect.x+Math.max(8,Math.round((manager.primaryDisplayRect.width-width)/2))
        y:manager.primaryDisplayRect.y+Math.max(30,Math.round((manager.primaryDisplayRect.height-height)/4))
        // In the list's order, alphabetical as in Mac OS 9's Control Panels folder.
        AppearanceDialog {id:appearanceDialog;sessionManager:manager;settings:desktop.appearance
            onPlacePictureRequested:desktopPictureDialog.edit()}
        AppleMenuOptionsPanel {id:appleMenuOptionsPanel;settings:desktop.appearance}
        // Tests substitute bluetoothPanel.service; the alert, strip module and Quick Controls follow it.
        BluetoothPanel {id:bluetoothPanel;service:manager.bluetooth
            onForgetRequested:function(path,name){forgetBluetoothDialog.path=path;forgetBluetoothDialog.name=name;forgetBluetoothDialog.open()}}
        ControlStripPanel {id:controlStripPanel;settings:desktop.appearance}
        DateTimePanel {id:dateTimePanel;settings:desktop.appearance}
        DesktopPictureDialog {id:desktopPictureDialog;settings:desktop.appearance}
        EnergySaverPanel {id:energyPanel;settings:manager.energy;sessionManager:manager}
        ExtensionsManagerPanel {id:extensionsManagerPanel;items:manager.startupItems;sessionManager:manager}
        FileExchangePanel {id:fileExchangePanel;catalog:manager.applicationCatalog}
        FingerprintsPanel {id:fingerprintsPanel;service:manager ? manager.fingerprints : null}
        GeneralControlsPanel {id:generalPanel;settings:desktop.appearance}
        // Listed only on a computer whose Handheld Daemon can hide its built-in controller.
        HandheldPanel {id:handheldPanel;service:manager ? manager.handheld : null}
        KeyboardPanel {id:keyboardPanel;settings:manager.input;onMenuShortcutsRequested:menuShortcutsDialog.edit()}
        LocationManagerPanel {id:locationManagerPanel;locations:manager.locations;wifi:wifiAlert.service;audio:soundPanel.service
            appearance:desktop.appearance;startupItems:manager.startupItems;files:manager}
        MemoryPanel {id:memoryPanel;info:manager.memoryInfo}
        MonitorsPanel {id:monitorsPanel;sessionManager:manager}
        MousePanel {id:mousePanel;settings:manager.input}
        // Tests substitute wifiAlert.service and quickControls.service; this panel follows both.
        NetworkPanel {id:networkPanel;service:wifiAlert.service;controls:quickControls.service
            onForgetRequested:function(path,name){forgetWifiDialog.path=path;forgetWifiDialog.name=name;forgetWifiDialog.open()}}
        NumbersPanel {id:numbersPanel;settings:manager.localeSettings}
        QuickControls {id:quickControls;service:manager.systemControls;bluetooth:bluetoothPanel.service}
        SoundPanel {id:soundPanel;service:manager.audio;alertSounds:manager.alertSounds;startupSound:manager.startupSound;systemSounds:manager.systemSounds}
        SpeechPanel {id:speechPanel;speech:manager.speech}
        StartupDiskPanel {id:startupDiskPanel;disk:manager.startupDisk;sessionManager:manager}
        TextPanel {id:textPanel;settings:manager.localeSettings}
    }
    // A silent alert (alert volume 0, or no sound player) flashes the menu bar, as Mac OS 9 did.
    Timer {id:menuFlash;interval:140}
    Connections {target:manager.alertSounds;function onFlash(){menuFlash.restart()}}
    BluetoothAlert {id:bluetoothAlert;sessionManager:manager;service:bluetoothPanel.service}
    // Tests substitute wifiAlert.service; the strip module and the dialogs below follow it.
    WifiAlert {id:wifiAlert;sessionManager:manager;service:manager.wifi}
    ShellDialog {
        id:forgetWifiDialog;objectName:"wifi-forget-dialog";sessionManager:manager;width:440;title:"Forget Network"
        alertSound:true
        property string path:"";property string name:""
        cancelIsDefault:true
        standardButtons:Dialog.Ok | Dialog.Cancel
        contentItem:Text {text:"Forget “"+forgetWifiDialog.name+"”? This computer will stop joining it, and its password will be removed.";textFormat:Text.PlainText;wrapMode:Text.WordWrap;font.pixelSize:12}
        onAccepted:wifiAlert.service.forgetNetwork(path)
    }
    // Why joining a network failed, as an alert.
    ShellDialog {
        id:wifiMessageDialog;objectName:"wifi-message-dialog";sessionManager:manager;width:440;title:"Wi-Fi"
        alertSound:true
        standardButtons:Dialog.Ok
        contentItem:Text {objectName:"wifi-message-text";text:wifiAlert.service?wifiAlert.service.message:"";textFormat:Text.PlainText;wrapMode:Text.WordWrap;font.pixelSize:12}
        Connections {target:wifiAlert.service;function onMessageChanged(){if(wifiAlert.service.message)wifiMessageDialog.open()}}
        onClosed:if(wifiAlert.service)wifiAlert.service.clearMessage()
    }
    // After a display is turned on or off: keep it, or have it undone (also after 15 seconds,
    // by the session supervisor, so a dark or unreadable screen comes back by itself).
    ShellDialog {
        id:displayKeepDialog;objectName:"monitors-keep-dialog";sessionManager:manager;width:420;title:"Monitors"
        alertSound:true
        cancelIsDefault:true
        standardButtons:Dialog.Ok | Dialog.Cancel
        property int seconds:15
        contentItem:Text {
            objectName:"monitors-keep-text"
            text:"Keep this display setting? The previous one comes back in "+displayKeepDialog.seconds+(displayKeepDialog.seconds===1?" second.":" seconds.")
            textFormat:Text.PlainText;wrapMode:Text.WordWrap;font.pixelSize:12
        }
        Component.onCompleted:{standardButton(Dialog.Ok).text="Keep";standardButton(Dialog.Cancel).text="Revert"}
        Timer {interval:1000;repeat:true;running:displayKeepDialog.visible;onTriggered:displayKeepDialog.seconds=Math.max(0,displayKeepDialog.seconds-1)}
        onAboutToShow:seconds=15
        onAccepted:manager.keepDisplayChange()
        onRejected:manager.revertDisplayChange()
    }
    GameModeWindow {
        id:gameModeWindow;sessionManager:manager
        // After the dialog has let go of the keyboard: the desktop won't close under a dialog.
        onLaunchRequested:id=>Qt.callLater(function(){
            manager.launchGameMode(id,desktop.openShellApplications().map(function(w){return String(w.id).slice(6)}))})
    }
    Connections {
        target:manager
        function onDisplayLayoutChanged() {
            if(manager.displayChangePending && !displayKeepDialog.visible)displayKeepDialog.open()
            else if(!manager.displayChangePending && displayKeepDialog.visible)displayKeepDialog.close()
        }
    }
    // Spring-loaded folders: a drag held a second over a desktop folder, disk or Trash opens it, so
    // the drop can go into its window (Mac OS 9).
    Timer {
        id:springTimer;interval:manager.finderPreferences.springDelayMs
        property string target:desktopFiles?desktopFiles.dropTarget:""
        onTargetChanged:if(target!=="" && manager.finderPreferences.springLoaded)restart();else stop()
        onTriggered:if(desktopFiles.dropTarget===target)desktopFiles.springOpen(target)
    }
    Repeater {
        model:desktop.menuOutputs.length
        ApplicationSwitcher {
            required property int index
            readonly property var output:desktop.menuOutputs[index]
            z:7990;sessionManager:manager;settings:desktop.appearance
            screenRect:Qt.rect(output.x,output.y,output.width,output.height)
            placement:desktop.switcherState(output.name)
            applications:desktop.applicationsFor(desktop.multipleMenuBars ? output.name : "")
            onChosen:function(id){desktop.activateListedApplication(id,desktop.multipleMenuBars ? output.name : "")}
            onPlacementRequested:function(shown,x,y){desktop.saveSwitcher(output.name,shown,x,y)}
        }
    }
    // The palette's outline, dotted, following the pointer while it is torn off the menu.
    Canvas {
        id:tearOutline;objectName:"application-switcher-outline";z:10002
        visible:desktop.tearingSwitcher
        x:desktop.tearPoint.x-width/2;y:desktop.tearPoint.y;width:158;height:20+Math.max(1,desktop.applicationsFor(desktop.menuOutput).length)*24
        onVisibleChanged:if(visible)requestPaint()
        onPaint:{let c=getContext("2d");c.clearRect(0,0,width,height);c.fillStyle="#333"
            for(let x=0;x<width;x+=2){c.fillRect(x,0,1,1);c.fillRect(x,height-1,1,1)}
            for(let y=0;y<height;y+=2){c.fillRect(0,y,1,1);c.fillRect(width-1,y,1,1)}}
    }
    ControlStrip {id:desktopControlStrip;z:8000;sessionManager:manager;settings:desktop.appearance;openModule:desktop.stripModule;zoom:desktop.barScale
        personalFolder:manager.personalAssets;personalIcons:manager.personalStripIcons
        extraModules:manager.statusItems ? manager.statusItems.items.map(function(i){return {command:"status:"+i.key,name:i.title,icon:i.icon,statusId:i.id}}) : []
        onModuleRequested:function(module,anchor){desktop.openStripModule(module,anchor)}
        // Sound Volume's slider sets the level through Quick Controls, unmuting first.
        volume:(quickControls.values||({})).volume||null
        onSliderOpened:quickControls.service.refresh()
        onVolumeChosen:function(value){
            let volume=(quickControls.values||({})).volume||({})
            if(volume.muted && value>0)quickControls.service.set("mute",0)
            quickControls.service.set("volume",value)
        }}
    // A tray item that disappears takes its open menu with it.
    Connections {
        target:manager.statusItems
        function onItemsChanged() {
            if(desktop.stripModule.startsWith("status:") &&
               !manager.statusItems.items.some(function(i){return "status:"+i.key===desktop.stripModule}))desktop.closeMenu()
        }
    }
    // A brief level display for the hardware keys, in the Platinum style.
    Rectangle {
        id: levelIndicator
        objectName:"level-indicator"
        property string control:"volume"
        property int value:0
        property bool muted:false
        visible:false;z:9500;width:236;height:64;color:"#ddd";border.color:"#222"
        x:manager.primaryDisplayRect.x+(manager.primaryDisplayRect.width-width)/2
        y:manager.primaryDisplayRect.y+manager.primaryDisplayRect.height-height-96
        Rectangle{x:1;y:1;width:parent.width-2;height:1;color:"white"}
        Rectangle{x:1;y:1;width:1;height:parent.height-2;color:"white"}
        Row {
            x:14;anchors.verticalCenter:parent.verticalCenter;spacing:12
            StripGlyph {width:32;height:32;kind:levelIndicator.control==="brightness"?"monitors":"sound";anchors.verticalCenter:parent.verticalCenter}
            Column {
                spacing:5
                Text {objectName:"level-indicator-label";font.pixelSize:12
                      text:levelIndicator.control==="brightness"?"Brightness":levelIndicator.muted?"Volume (muted)":"Volume"}
                Row {
                    spacing:2
                    Repeater {
                        model:16
                        Rectangle {
                            required property int index
                            width:9;height:14;border.color:"#222"
                            color:!levelIndicator.muted && index<Math.round(levelIndicator.value*16/100)?desktop.menuAccent:"white"
                        }
                    }
                }
            }
        }
        Timer {id:levelTimer;interval:1500;onTriggered:levelIndicator.visible=false}
    }
    NotificationAlerts {z:9000;server:manager.notifications;x:manager.primaryDisplayRect.x+manager.primaryDisplayRect.width-width-8;y:manager.primaryDisplayRect.y+34}
    ShellDialog {
        id:nameDialog;objectName:"desktop-name-dialog";sessionManager:manager;width:400
        property string operation:"create"
        property string targetKey:""
        standardButtons:Dialog.Ok | Dialog.Cancel
        contentItem:Column {
            spacing:12
            Text {text:"Name:";textFormat:Text.PlainText;font.pixelSize:12}
            TextField {
                id:nameField;objectName:"desktop-name-field";width:parent.width;selectByMouse:true;font.pixelSize:12
                color:"black";selectionColor: typeof manager !== "undefined" && manager ? manager.appearance.highlightColor : "#ccccff"; selectedTextColor: typeof manager !== "undefined" && manager ? manager.appearance.highlightTextColor : "black"
                background:FieldBackground{}
                onAccepted:nameDialog.accept()
                Keys.onPressed:function(event){if(event.key===Qt.Key_A && (event.modifiers & Qt.MetaModifier)){selectAll();event.accepted=true}}
            }
        }
        onOpened:{nameField.forceActiveFocus();nameField.selectAll()}
        onAccepted:if(operation==="rename")desktopFiles.renameItem(targetKey,nameField.text);else desktopFiles.createFolder(nameField.text)
    }
    PageSetupDialog {id:pageSetupDialog;sessionManager:manager;printing:manager.printing}
    DesktopViewOptionsDialog {id:desktopViewOptions;sessionManager:manager;preferences:manager.finderPreferences;personalFolder:manager.personalAssets}
    function applyDesktopView() {
        const view=manager.finderPreferences.desktopView
        desktopFiles.setGrid(manager.finderPreferences.gridSpacing,view.size)
        desktopFiles.setArrangement(view.arrangement,view.keepBy)
    }
    Connections {target:manager.finderPreferences;function onChanged(){desktop.applyDesktopView()}}
    Item {Component.onCompleted:desktop.applyDesktopView()}
    // Help ▸ Show Balloons: one balloon for whatever the pointer is over.
    Balloon {id:balloonHelp}
    property var balloonOwner:null
    function hoverBalloon(item, hovered, what, px, py) {
        if(!manager.finderPreferences.balloons || !hovered || !what){
            if(balloonOwner===item){balloonOwner=null;balloonHelp.text=""}
            return
        }
        const words=manager.finderPreferences.balloonText(what)
        if(!words.text){if(balloonOwner===item){balloonOwner=null;balloonHelp.text=""};return}
        balloonOwner=item
        balloonHelp.target=item.mapToItem(desktop,px,py)
        balloonHelp.title=words.title;balloonHelp.text=words.text
    }
    // A menu row's balloon: its command's, or the desktop's own items' (by action).
    function menuBalloon(row, lit) {
        const entry=row.modelData
        const what=entry.command || ({"lock-screen":"special.lock-screen","quit":"special.log-out","game-mode":"game-mode","about":"about"})[entry.action] || ""
        hoverBalloon(row, lit && !menuKeyboardMode, what, row.width, row.height/2)
    }
    Connections {target:manager.finderPreferences;function onChanged(){if(!manager.finderPreferences.balloons){desktop.balloonOwner=null;balloonHelp.text=""}}}
    function iconBalloon(entry) {
        if(entry.entryKey==="volume")return "startup-disk"
        return ({trash:"trash",disk:"disk",folder:"folder",application:"application",launcher:"application",link:"alias"})[entry.entryKind] || "document"
    }
    PreferencesWindow {
        id:preferencesWindow
        preferences:manager.finderPreferences
        personalFolder:manager.personalAssets
        z:front?3994:desktop.belowPasswordBox(preferencesWindow,0.79)
        x:manager.primaryDisplayRect.x+Math.max(8,Math.round((manager.primaryDisplayRect.width-width)/2))
        y:manager.primaryDisplayRect.y+Math.max(30,Math.round((manager.primaryDisplayRect.height-height)/4))
        onRaised:desktop.bringShellWindowForward(preferencesWindow)
    }
    // Special ▸ Erase Disk…: the disk described, then refused with 9.2.2's words or asked about.
    EraseDiskDialog {id:eraseDiskDialog;sessionManager:manager;eraser:manager.eraseDisk;personalFolder:manager.personalAssets}
    Connections {
        target:manager.eraseDisk
        function onDescribed() {
            const eraser=manager.eraseDisk
            if(eraser.error!=="")desktop.statusMessage=eraser.error
            else if(eraser.disk.refusal)desktop.statusMessage=eraser.disk.refusal
            else eraseDiskDialog.ask()
        }
        function onChanged() {
            const eraser=manager.eraseDisk
            if(!eraser.erasing && eraser.error!=="" && !eraser.describing && !eraseDiskDialog.visible)desktop.statusMessage=eraser.error
        }
    }
    // While it erases (after the password): what it is doing, as 9.2.2's small progress window.
    ShellDialog {
        id:eraseProgressDialog;objectName:"erase-disk-progress";sessionManager:manager;width:360;title:"Erase Disk"
        visible:manager.eraseDisk.erasing && manager.eraseDisk.progress!=="" && !manager.eraseDisk.progress.startsWith("Waiting")
        closePolicy:Popup.NoAutoClose
        standardButtons:Dialog.NoButton
        contentItem:Text {text:manager.eraseDisk.progress;textFormat:Text.PlainText;font.pixelSize:12}
    }
    MenuShortcutsDialog {id:menuShortcutsDialog;sessionManager:manager;shortcuts:manager.menuShortcuts}
    Connections {
        target:manager.printing
        function onPrinted(title) { desktop.statusMessage="“"+title+"” was sent to the printer." }
    }
    ShellDialog {
        id:emptyTrashDialog;objectName:"empty-trash-dialog";sessionManager:manager;width:460;title:"Empty Trash"
        alertSound:true
        property string message:""
        cancelIsDefault:true
        standardButtons:Dialog.Ok | Dialog.Cancel
        contentItem:Text {text:emptyTrashDialog.message;textFormat:Text.PlainText;wrapMode:Text.WordWrap;font.pixelSize:12}
        onAccepted:{desktop.interfaceSound("ftrs");desktopFiles.emptyTrash()}
    }
    ShellDialog {
        id:forgetBluetoothDialog;objectName:"bluetooth-forget-dialog";sessionManager:manager;width:440;title:"Forget Device"
        alertSound:true
        property string path:"";property string name:""
        cancelIsDefault:true
        standardButtons:Dialog.Ok | Dialog.Cancel
        contentItem:Text {text:"Forget “"+forgetBluetoothDialog.name+"”? To use it again, you will need to pair it again.";textFormat:Text.PlainText;wrapMode:Text.WordWrap;font.pixelSize:12}
        onAccepted:bluetoothPanel.service.forgetDevice(path)
    }
    ShellDialog {
        id:messageDialog;objectName:"desktop-message-dialog";sessionManager:manager;width:460;title:"Platinum Dreams"
        alertSound:true
        standardButtons:Dialog.Ok
        contentItem:Text {text:desktop.statusMessage;textFormat:Text.PlainText;wrapMode:Text.WordWrap;font.pixelSize:12}
    }
    Connections {target:messageDialog;function onClosed(){desktop.statusMessage=""}}
}
