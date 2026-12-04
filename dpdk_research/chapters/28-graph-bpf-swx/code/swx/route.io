; route pipeline I/O: one pcap source (reads ../in.pcap once), two sinks.
; The drop port (out 2) is added automatically by the pipeline builder.
port in 0 source mempool MEMPOOL0 file ./in.pcap loop 1 packets 0
port out 0 sink file ./route_out0.pcap
port out 1 sink file ./route_out1.pcap
