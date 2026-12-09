// Included inside each PEG driver by the optional source-banks A/B regression.
`define BANK_TEST_PE top.worker[p].peg.pe
integer issue_trace;
initial issue_trace=$fopen($sformatf("issue_%0d.csv",p),"w");
always @(posedge clk) if (!rst && (`BANK_TEST_PE.start || (|`BANK_TEST_PE.issue) ||
       (|`BANK_TEST_PE.scale_mask) || (`BANK_TEST_PE.ack_ready && `BANK_TEST_PE.ack_valid)))
    $fdisplay(issue_trace,"%0d,%h,%h,%h,%h,%h,%h",cycle,`BANK_TEST_PE.start,`BANK_TEST_PE.gid,
              `BANK_TEST_PE.issue,`BANK_TEST_PE.lane_active,`BANK_TEST_PE.scale_mask,
              `BANK_TEST_PE.ack_ready && `BANK_TEST_PE.ack_valid);
`undef BANK_TEST_PE
