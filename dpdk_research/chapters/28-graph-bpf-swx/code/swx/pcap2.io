; SWX pipeline I/O for l2fwd: two pcap-file source ports that each read
; ../in.pcap exactly once ("loop 1"; "loop 0" would mean forever), and two
; pcap-file sink ports. Paths are relative to the code/ directory, where
; run.sh starts dpdk-pipeline.
port in 0 source mempool MEMPOOL0 file ./in.pcap loop 1 packets 0
port in 1 source mempool MEMPOOL0 file ./in.pcap loop 1 packets 0
port out 0 sink file ./swx_out0.pcap
port out 1 sink file ./swx_out1.pcap
