// Command aetherpd-service provides authenticated local control of AetherPD.
package main

import (
	"context"
	"flag"
	"fmt"
	"log"
	"net/http"
	"os"
	"time"
)

const serviceVersion = "0.1.0"

func main() {
	if runPDSessionMode() || runPDReceiveGuardianMode() {
		return
	}
	state := flag.String("state", "", "private AetherPD state directory")
	runtime := flag.String("run-dir", "", "volatile AetherPD runtime directory")
	api := flag.String("api", fmt.Sprintf(":%d", ServicePort), "local AetherPD API listen address")
	radio := flag.String("radio", "127.0.0.1", "local radio API address")
	flag.Parse()
	if *radio != "127.0.0.1" || (*api != fmt.Sprintf(":%d", ServicePort) && *api != fmt.Sprintf("127.0.0.1:%d", ServicePort)) {
		log.Fatal("only the fixed local radio and AetherPD API port are supported")
	}
	pd, err := startInheritedAetherPD()
	if err != nil {
		log.Fatalf("AetherPD startup: %v", err)
	}
	node := &Node{StateDir: *state, RunDir: *runtime, pdProcess: pd}
	if err = node.validateState(); err != nil {
		log.Printf("AetherPD credential unavailable: %v", err)
	}
	configureServiceRestart(node)
	server := &http.Server{Addr: *api, Handler: NewAPI(node), ReadHeaderTimeout: 5 * time.Second,
		ReadTimeout: 10 * time.Second, WriteTimeout: 120 * time.Second, MaxHeaderBytes: 8 << 10}
	log.Printf("aetherpd-service %s starting", serviceVersion)
	finished := make(chan error, 1)
	go func() { finished <- server.ListenAndServe() }()
	select {
	case err = <-finished:
		if err != nil && err != http.ErrServerClosed {
			log.Print(err)
			os.Exit(1)
		}
	case <-node.serviceRestart:
		ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
		err = server.Shutdown(ctx)
		cancel()
		if err != nil {
			log.Fatalf("control restart could not retire HTTP requests: %v", err)
		}
		if err = reexecControlService(); err != nil {
			log.Fatalf("control restart failed: %v", err)
		}
	}
}
