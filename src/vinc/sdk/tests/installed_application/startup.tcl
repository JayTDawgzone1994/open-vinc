# Tests catch their own assertions so failure still requests orderly shutdown.
# No Python, Node, curl or custom user main is needed to exercise the installed app.
proc httpGet {port route {token ""}} {
    set channel [socket 127.0.0.1 $port]
    fconfigure $channel -translation binary -blocking 0
    set headers "GET $route HTTP/1.1\r\nHost: 127.0.0.1:$port\r\nConnection: close\r\nX-Vinc-UI: 1\r\n"
    if {$token ne ""} { append headers "Authorization: Bearer $token\r\n" }
    puts -nonewline $channel "${headers}\r\n"
    flush $channel
    set response ""
    set deadline [expr {[clock milliseconds] + 5000}]
    while {![eof $channel]} {
        append response [read $channel]
        if {[clock milliseconds] > $deadline} {
            close $channel
            error "HTTP timeout"
        }
        after 10
    }
    close $channel
    if {![string match "HTTP/1.1 200*" $response]} { error "HTTP failure: $response" }
    return $response
}

if {[catch {
    param set vinc.pub_default_slots 3
    param set vinc.pub_default_message_bytes 8192
    AppSender [info nameofexecutable]
    AppReader [info nameofexecutable]
    shell health reader
    sender identity
    reader identity
    if {[sender defaults] != 0} { error "Installed Publisher defaults mismatch" }
    recorder record [file join $::vinc::app_dir recorded] --all
    sender push
    set deadline [expr {[clock milliseconds] + 5000}]
    while {[reader last] != 0} {
        if {[clock milliseconds] > $deadline} { error "No custom message received" }
        after 20
    }
    # Repeated publication spans Recorder discovery without assuming exact pump timing.
    for {set sample 0} {$sample < 12} {incr sample} {
        sender loan
        after 100
    }
    recorder status
    recorder finish
    if {[file isdirectory [file join $::vinc::app_dir runtime ui app]]} {
        param get vinc.shell_port
        param get ui.port
        set port 31411
        if {[info exists ::env(VINC_TEST_UI_PORT)]} {
            set port $::env(VINC_TEST_UI_PORT)
        }
        ui status
        set session [httpGet $port /api/session]
        if {![regexp {"token":"([^"]+)"} $session unused token]} { error "Missing UI token" }
        httpGet $port /api/ui
        set deadline [expr {[clock milliseconds] + 5000}]
        while {1} {
            set preview [httpGet $port /api/topics/preview?api=4&topic=installed%2Fcustom $token]
            if {[string match {*"state":"ready"*} $preview] && [string match {*value: *} $preview]} { break }
            if {[clock milliseconds] > $deadline} { error "Custom UI preview not ready: $preview" }
            after 30
        }
        puts "CUSTOM_UI_PREVIEW_OK"
        set modules [httpGet $port /api/graph?api=6&visibility=in_use&kind=modules $token]
        if {![string match {*"reason":"reader_ready"*} $modules]} {
            error "Missing relocated reader health in Graph: $modules"
        }
        # This fixture has only one Topic. Its Publisher must be in the first page.
        set graph [httpGet $port /api/graph?api=6&visibility=in_use&kind=connections $token]
        if {![string match {*"apiVersion":6*} $graph]
                || ![string match {*"complete":true*} $graph]
                || ![string match {*"topic":"installed/custom"*} $graph]
                || ![string match {*"role":"publish"*} $graph]} {
            error "Missing custom Publisher in Graph: $graph"
        }
    }
    puts "APPLICATION_FLOW_OK"
} diagnostic]} {
    puts "APPLICATION_FLOW_FAILED: $diagnostic"
}
exit
