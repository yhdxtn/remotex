package transport

import (
	"context"
	"errors"
	"net"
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
	if err := agent.OnCandidate(func(candidate ice.Candidate) {
		if candidate == nil {
			close(complete)
		}
	}); err != nil {
		_ = agent.Close()
		return nil, err
	}
	if err := agent.GatherCandidates(); err != nil {
		_ = agent.Close()
		return nil, err
	}
	return &Endpoint{agent: agent, gathered: complete}, nil
}

func (e *Endpoint) Description(ctx context.Context) (Description, error) {
	if err := ctx.Err(); err != nil {
		return Description{}, err
	}
	select {
	case <-e.gathered:
	case <-ctx.Done():
		return Description{}, ctx.Err()
	}
	var result Description
	var err error
	result.UsernameFragment, result.Password, err = e.agent.GetLocalUserCredentials()
	if err != nil {
		return Description{}, err
	}
	candidates, err := e.agent.GetLocalCandidates()
	if err != nil {
		return Description{}, err
	}
	for _, candidate := range candidates {
		result.Candidates = append(result.Candidates, candidate.Marshal())
	}
	if len(result.Candidates) == 0 {
		return Description{}, errors.New("no local candidates")
	}
	return result, nil
}

func (e *Endpoint) Connect(ctx context.Context, remote Description, initiator bool) (net.Conn, error) {
	if len(remote.Candidates) > 64 {
		return nil, errors.New("too many remote candidates")
	}
	for _, encoded := range remote.Candidates {
		candidate, err := ice.UnmarshalCandidate(encoded)
		if err != nil {
			return nil, err
		}
		if err = e.agent.AddRemoteCandidate(candidate); err != nil {
			return nil, err
		}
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
