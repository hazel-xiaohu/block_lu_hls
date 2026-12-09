// Stripe order is (row_group, column). A column closes on group 7.
struct CommitColumn {
    ap_uint<2048> values;
    ap_uint<64> rows;
    ap_uint<64> inserted;
};

struct CommitStripe {
    Beat values;
    ap_uint<8> rows, inserted;
};

static void extract_stripes(hls::stream<Beat>& source, const ap_uint<64> present[64],
                            hls::stream<CommitStripe>& stripes,
                            hls::stream<ap_uint<7> >& counts) {
    ap_uint<7> count[64];
extract: for (unsigned s=0; s<512; ++s) {
#pragma HLS PIPELINE II=1
        unsigned group=s/64, c=s%64;
        Beat stripe=source.read();
        ap_uint<8> original=present[c].range(8*group+7,8*group);
        ap_uint<8> mask=original;
        ap_uint<4> stripe_count=0;
        for (unsigned b=0; b<8; ++b) {
#pragma HLS UNROLL
            if (stripe.range(32*b+30,32*b)!=0) mask[b]=1;
            stripe_count+=mask[b];
        }
        ap_uint<7> n=(group ? count[c] : ap_uint<7>(0)) + stripe_count;
        count[c]=n;
        if (group==7) counts.write(n);
        CommitStripe item={stripe,mask,ap_uint<8>(mask & ~original)};
        stripes.write(item);
    }
}

static void reorder_columns(hls::stream<CommitStripe>& stripes,
                            hls::stream<CommitColumn>& columns) {
    // A 64-deep distributed RAM per earlier row group gives seven concurrent reads.
    ap_uint<272> history[7][64];
#pragma HLS ARRAY_PARTITION variable=history complete dim=1
#pragma HLS BIND_STORAGE variable=history type=ram_s2p impl=lutram
reorder: for (unsigned s=0; s<512; ++s) {
#pragma HLS PIPELINE II=1
        unsigned group=s/64, c=s%64;
        CommitStripe item=stripes.read();
        if (group<7) {
            history[group][c]=(item.values,item.rows,item.inserted);
        } else {
            CommitColumn col;
            for (unsigned g=0; g<7; ++g) {
#pragma HLS UNROLL
                ap_uint<272> earlier=history[g][c];
                col.values.range(256*g+255,256*g)=earlier.range(271,16);
                col.rows.range(8*g+7,8*g)=earlier.range(15,8);
                col.inserted.range(8*g+7,8*g)=earlier.range(7,0);
            }
            col.values.range(2047,1792)=item.values;
            col.rows.range(63,56)=item.rows;
            col.inserted.range(63,56)=item.inserted;
            columns.write(col);
        }
    }
}

static void prefix_columns(hls::stream<ap_uint<7> >& counts,
                           hls::stream<Beat>& headers, hls::stream<unsigned>& lengths) {
    Word total=0;
    Beat word=0;
prefix: for (unsigned c=0; c<64; ++c) {
#pragma HLS PIPELINE II=1
        unsigned lane=c%8;
        word.range(32*lane+31,32*lane)=total;
        total+=counts.read();
        if (lane==7) headers.write(word);
        // The first eight columns can supply a bounded early payload burst.
        if (c==7) lengths.write(total>=16 ? 4u : unsigned(total/4));
    }
    headers.write(Beat(total));
    lengths.write((total+3)/4);
}

static void encode_columns(hls::stream<CommitColumn>& columns, hls::stream<Beat>& payload,
                           hls::stream<ap_uint<64> >& additions, unsigned& nfill) {
    Beat packed=0;
    ap_uint<2> lane=0;
    unsigned fills=0;
    CommitColumn col;
    ap_uint<64> rows=0;
    unsigned next_col=0;
records: while (next_col<64 || rows!=0) {
#pragma HLS PIPELINE II=1
        if (rows==0) {
            col=columns.read();
            rows=col.rows;
            ++next_col;
        } else {
            unsigned r=__builtin_ctzll(rows.to_uint64());
            rows &= rows-1;
            Word value=col.values.range(32*r+31,32*r);
            ap_uint<64> entry=(value,Word(r));
            packed.range(64*lane+63,64*lane)=entry;
            if (lane==3) {
                payload.write(packed);
                packed=0;
            }
            ++lane;
            if (col.inserted[r]) {
                additions.write((value,ap_uint<16>(next_col-1),ap_uint<16>(r)));
                ++fills;
            }
        }
    }
    if (lane!=0) payload.write(packed);
    nfill=fills;
}

static void write_csc(Beat* dst,hls::stream<Beat>& headers,hls::stream<unsigned>& lengths,
                      hls::stream<Beat>& payload) {
    dst[0]=headers.read();
    unsigned early=lengths.read();
early_payload: for (unsigned i=0; i<early; ++i) {
#pragma HLS PIPELINE II=1
        dst[9+i]=payload.read();
    }
header_write: for (unsigned i=1;i<9;++i) {
#pragma HLS PIPELINE II=1
        dst[i]=headers.read();
    }
    unsigned n=lengths.read();
payload_write: for (unsigned i=early;i<n;++i) {
#pragma HLS PIPELINE II=1
        dst[9+i]=payload.read();
    }
}

static void commit_stream(Beat* dst, const ap_uint<64> present[64],
                          hls::stream<Beat>& source,hls::stream<ap_uint<64> >& additions,
                          unsigned& nfill) {
#pragma HLS DATAFLOW
    // With all 64 final stripes buffered, prefix generation can always finish
    // even if the encoder is stalled waiting for an AXI burst to drain.
    hls::stream<CommitStripe> stripes;
#pragma HLS STREAM variable=stripes depth=64
#pragma HLS BIND_STORAGE variable=stripes type=fifo impl=srl
    hls::stream<CommitColumn> columns;
#pragma HLS STREAM variable=columns depth=2
    hls::stream<ap_uint<7> > counts;
    hls::stream<Beat> headers, payload;
    hls::stream<unsigned> lengths;
#pragma HLS STREAM variable=headers depth=9
#pragma HLS BIND_STORAGE variable=headers type=fifo impl=srl
#pragma HLS STREAM variable=payload depth=16
#pragma HLS BIND_STORAGE variable=payload type=fifo impl=srl
    extract_stripes(source,present,stripes,counts);
    reorder_columns(stripes,columns);
    prefix_columns(counts,headers,lengths);
    encode_columns(columns,payload,additions,nfill);
    write_csc(dst,headers,lengths,payload);
}
