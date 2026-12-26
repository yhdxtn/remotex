package transport

import (
	"context"
	"errors"
	"net"
	"sync"
	"time"

	"github.com/pion/ice/v4"
	"github.com/pion/stun/v4"
)

// Description is exchanged over an authorized signaling channel before Dial.
type Description struct {
	UsernameFragment string
	Password         string
	Candidates       []string
}

// Endpoint owns one ICE generation and one nominated datagram connection.
type Endpoint struct {
	agent    *ice.Agent
	gathered <-chan struct{}
	changed  <-chan struct{}

	remoteMu    sync.Mutex
	remoteCount int
}

// DesktopOptions bounds the wait for blocked STUN while TURN is gathered
// independently. Prefer direct candidates for ten connectivity check cycles
// before nominating an available relay.
func DesktopOptions() []ice.AgentOption {
	return []ice.AgentOption{
		ice.WithNetworkTypes([]ice.NetworkType{ice.NetworkTypeUDP4}),
		ice.WithSTUNGatherTimeout(1200 * time.Millisecond),
		ice.WithCheckInterval(100 * time.Millisecond),
		ice.WithSrflxAcceptanceMinWait(250 * time.Millisecond),
		ice.WithPrflxAcceptanceMinWait(500 * time.Millisecond),
		ice.WithRelayAcceptanceMinWait(time.Second),
	}
}

func Gather(ctx context.Context, servers []*stun.URI, options ...ice.AgentOption) (*Endpoint, Description, error) {
	ep, err := StartGather(servers, options...)
	if err != nil {
		return nil, Description{}, err
	}
	desc, err := ep.Description(ctx)
	if err != nil {
		_ = ep.Close()
		return nil, Description{}, err
	}
	return ep, desc, nil
}

// StartGather lets the host prepare its engine and credentials while Pion
// gathers candidates. The caller owns the endpoint even if setup is cancelled.
func StartGather(servers []*stun.URI, options ...ice.AgentOption) (*Endpoint, error) {
	opts := []ice.AgentOption{
		ice.WithUrls(servers),
		ice.WithNetworkTypes([]ice.NetworkType{ice.NetworkTypeUDP4, ice.NetworkTypeUDP6}),
		ice.WithMulticastDNSMode(ice.MulticastDNSModeDisabled),
	}
	agent, err := ice.NewAgentWithOptions(append(opts, options...)...)
	if err != nil {
		return nil, err
	}
	complete := make(chan struct{})
	changed := make(chan struct{}, 1)
	if err := agent.OnCandidate(func(candidate ice.Candidate) {
		if candidate == nil {
			close(complete)
			return
		}
		// Coalesce interface bursts. Never block Pion on signaling or HTTPS.
		select {
		case changed <- struct{}{}:
		default:
		}
	}); err != nil {
		_ = agent.Close()
		return nil, err
	}
	if err := agent.GatherCandidates(); err != nil {
		_ = agent.Close()
		return nil, err
	}
	return &Endpoint{agent: agent, gathered: complete, changed: changed}, nil
}

// Gathered closes when all local STUN and TURN transactions have finished.
func (e *Endpoint) Gathered() <-chan struct{} { return e.gathered }

func (e *Endpoint) Description(ctx context.Context) (Description, error) {
	desc, _, err := e.description(ctx, nil)
	return desc, err
}

// NextDescription returns a snapshot on candidate changes, and whether the
// generation is complete. A single signaling writer consumes these updates.
func (e *Endpoint) NextDescription(ctx context.Context) (Description, bool, error) {
	return e.description(ctx, e.changed)
}

func (e *Endpoint) description(ctx context.Context, changed <-chan struct{}) (Description, bool, error) {
	if err := ctx.Err(); err != nil {
		return Description{}, false, err
	}
	select {
	case <-changed:
	case <-e.gathered:
	case <-ctx.Done():
		return Description{}, false, ctx.Err()
	}
	// Check completion before taking the snapshot so the last candidate
	// can never be omitted if gathering completes concurrently.
	complete := false
	select {
	case <-e.gathered:
		complete = true
	default:
	}
	var result Description
	var err error
	result.UsernameFragment, result.Password, err = e.agent.GetLocalUserCredentials()
	if err != nil {
		return Description{}, false, err
	}
	candidates, err := e.agent.GetLocalCandidates()
	if err != nil {
		return Description{}, false, err
	}
	for _, candidate := range candidates {
		result.Candidates = append(result.Candidates, candidate.Marshal())
	}
	if len(result.Candidates) == 0 {
		return Description{}, false, errors.New("no local candidates")
	}
	return result, complete, nil
}

// AddRemoteCandidates can run concurrently with Connect. Apply the same
// candidate budget to the initial offer and all subsequent batches combined.
func (e *Endpoint) AddRemoteCandidates(candidates []string) error {
	e.remoteMu.Lock()
	defer e.remoteMu.Unlock()
	if len(candidates) > 64-e.remoteCount {
		return errors.New("too many remote candidates")
	}
	for _, encoded := range candidates {
		candidate, err := ice.UnmarshalCandidate(encoded)
		if err != nil {
			return errors.New("invalid remote ICE candidate")
		}
		if err = e.agent.AddRemoteCandidate(candidate); err != nil {
			return err
		}
		e.remoteCount++
	}
	return nil
}

func (e *Endpoint) Connect(ctx context.Context, remote Description, initiator bool) (net.Conn, error) {
	if err := e.AddRemoteCandidates(remote.Candidates); err != nil {
		return nil, err
	}
	if initiator {
		return e.agent.Dial(ctx, remote.UsernameFragment, remote.Password)
	}
	return e.agent.Accept(ctx, remote.UsernameFragment, remote.Password)
}

func (e *Endpoint) Close() error { return e.agent.Close() }

type Path struct {
	Local     string
	Remote    string
	Relayed   bool
	RoundTrip time.Duration
}

func (e *Endpoint) SelectedPath() (Path, error) {
	pair, err := e.agent.GetSelectedCandidatePair()
	if err != nil {
		return Path{}, err
	}
	if pair == nil {
		return Path{}, errors.New("no nominated pair")
	}
	local, remote := pair.Local.Type(), pair.Remote.Type()
	path := Path{Local: local.String(), Remote: remote.String(), Relayed: local == ice.CandidateTypeRelay || remote == ice.CandidateTypeRelay}
	if stats, ok := e.agent.GetSelectedCandidatePairStats(); ok {
		path.RoundTrip = time.Duration(stats.CurrentRoundTripTime * float64(time.Second))
	}
	return path, nil
}
