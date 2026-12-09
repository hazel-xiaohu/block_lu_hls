    wire is_getrf=id==100 || id==103 || id==106;
    wire is_tstrf=id==102 || id==105 || id==108 || id==112 || id==113;
    wire is_panel=is_getrf || is_tstrf;
    wire [5:0] panel_k;
    wire [P-1:0][5:0] panel_j;
    logic [63:0] pa[64],pl[64],pu[64];
    logic [255:0] upper[512],gold_u[512];
    wire [P-1:0][63:0] target_patterns;
    wire [P-1:0] u_stored;
    wire [P-1:0][31:0] u_values;
    for(genvar p=0;p<P;p++) begin
        assign target_patterns[p]=pa[panel_j[p]];
        assign u_stored[p]=pu[panel_j[p]][panel_k];
        assign u_values[p]=upper[{panel_k[5:3],panel_j[p]}][32*panel_k[2:0]+:32];
    end
    wire [31:0] external_diag=upper[{panel_k[5:3],panel_k}][32*panel_k[2:0]+:32];
    int len_l,len_u,published,scaled,cross_updates;
    int stripe_count,requested,empty_cols;
    logic [8:0] expected_addr[512];
    wire second_image=is_getrf && tile.control.writing_u;
    wire fail_factor=id==100 && ($test$plusargs("fail_l") || $test$plusargs("fail_u"));
    wire bad_csc=id==108 && $test$plusargs("bad_csc");
    wire inject_read=id==108 && $test$plusargs("fixed_read_error");
    wire inject_write=id==108 && $test$plusargs("fixed_write_error");
    wire bad_b=inject_write || fail_factor && (second_image==$test$plusargs("fail_u"));
    always @(posedge clk) begin
        if(task_valid && task_ready) begin empty_cols<=0;published<=0;scaled<=0;cross_updates<=0;end
        else if(is_panel) begin
            if(tile.pe.panel_control.run && tile.pe.panel_control.skip_empty_column) empty_cols<=empty_cols+1;
            if(tile.pe.panel_control.state==tile.pe.panel_control.PUBLISH && !tile.pe.panel_control.pending)
                published<=published+1;
            scaled<=scaled+$countones(tile.pe.scale_retired);
            for(int p=0;p<P;p++) if(tile.pe.issue[p] && tile.pe.owner!=p) cross_updates<=cross_updates+1;
        end
    end

    int unvisited_groups, structural_skips, numeric_skips, issued_groups;
    always @(posedge clk) begin
        if(task_valid && task_ready) begin
            unvisited_groups<=0; structural_skips<=0; numeric_skips<=0; issued_groups<=0;
        end else if(is_panel && tile.pe.panel_control.run) begin
            if(tile.pe.panel_control.skip_all_groups || tile.pe.panel_control.skip_empty_column) unvisited_groups<=unvisited_groups+64/P;
            if(tile.pe.panel_control.skip_structural) structural_skips<=structural_skips+1;
            if(tile.pe.panel_control.skip_numeric) numeric_skips<=numeric_skips+1;
            if(tile.pe.panel_control.state==tile.pe.panel_control.DRAIN && !tile.pe.panel_control.pending)
                issued_groups<=issued_groups+1;
        end
        if(is_panel && result_valid && result_ready && result_status==0)
            $display("PANEL_GROUPS %0d,%0d,%0d,%0d,%0d",id,unvisited_groups,structural_skips,numeric_skips,issued_groups);
    end
