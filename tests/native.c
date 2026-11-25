#include "svrf.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int eq(const svrf_value *v,const char *s) {
    svrf_string t=svrf_text(v);
    return t.size==strlen(s) && !memcmp(t.data,s,t.size);
}
static const svrf_value *statement(const svrf_result *r,size_t i) {
    return svrf_at(svrf_field(svrf_root(r),"statements"),i);
}
static svrf_visit visit(void *ctx,const svrf_value *n) {
    size_t *calls=ctx; (*calls)++;
    return !strcmp(svrf_node_kind(n),"RuleCheckBlock") ? SVRF_SKIP_CHILDREN : SVRF_VISIT_CHILDREN;
}
static void policy_tests(void) {
    const char doc[]="R { COPY EXTERNAL\n COPY MISSING\n COPY MISSING\n}\n#ENCRYPT\n|\n#ENDCRYPT";
    const char spec[]="{\"rules\":[{\"file_globs\":[\"deck.1[3-6]?\"],\"external_symbols\":[\"eXTe\\u0072nal\"]}],"
                      "\"unused\":{\"meta\":[true,1e+2,null,\"\\ud83d\\udcd6\"]}}";
    const char cond[]="#IFDEF FLAG\nLAYER CAND 1\n#ENDIF\nR { COPY CAND\nCOPY CAND\n}";
    const char *bad[]={"{", "[]", "{\"rules\":[{},]}", "{\"external_symbols\":[\"\\ud800\"]}", "{\"unknown\":01}"};
    svrf_validation_options opts={0}; svrf_result *r; svrf_manifest *m; svrf_policy_counts p;
    size_t i,n=0;
    for (i=0;i<sizeof(bad)/sizeof(*bad);i++) assert(svrf_manifest_parse(bad[i],strlen(bad[i]),&m)==SVRF_BAD_ARGUMENT && !m);
    assert(svrf_manifest_parse(spec,sizeof(spec)-1,&m)==SVRF_OK);
    opts.practical=1; opts.filename="decks/deck.15a"; opts.manifest=m;
    assert(svrf_validate(doc,sizeof(doc)-1,&opts,&r)==SVRF_OK);
    p=svrf_policy(r);
    assert(p.raw_unresolved==3 && p.deduped_unresolved==2 && p.manifest_resolved==1 && p.remaining_unresolved==1);
    assert(eq(svrf_at(svrf_resolved_symbols(r),0),"EXTERNAL"));
    assert(svrf_diagnostic_count(r)==2 && svrf_valid(r));
    assert(!strcmp(svrf_diagnostic_at(r,0)->code,"semantic.reference.external_candidate"));
    assert(!strcmp(svrf_diagnostic_at(r,1)->code,"validation.encrypted_blocks.possible_hidden_definitions"));
    assert(svrf_profile_size(r)==2 && svrf_feature_count(r,"encrypted_block")==1 && svrf_feature_count(r,"rule_check")==1);
    assert(svrf_walk(svrf_root(r),visit,&n)==SVRF_OK && n==3); svrf_free(r);
    opts.filename="other"; assert(svrf_validate(doc,sizeof(doc)-1,&opts,&r)==SVRF_OK && svrf_policy(r).manifest_resolved==0); svrf_free(r);
    opts.filename="deck.15a"; opts.parser.strict=1;
    assert(svrf_validate(doc,sizeof(doc)-1,&opts,&r)==SVRF_OK && !svrf_valid(r));
    p=svrf_policy(r); assert(p.manifest_resolved==0 && p.remaining_unresolved==3); svrf_free(r);
    opts.parser.strict=0;
    assert(svrf_validate(cond,sizeof(cond)-1,&opts,&r)==SVRF_OK && svrf_diagnostic_count(r)==1);
    assert(svrf_diagnostic_at(r,0)->occurrences==2); svrf_free(r);
    svrf_manifest_free(m);
    assert(svrf_validate_file("",NULL,&r)==SVRF_IO_ERROR);
    assert(!strcmp(svrf_diagnostic_at(r,0)->code,"validation.read_error")); svrf_free(r);
    opts=(svrf_validation_options){0}; opts.filename="<virtual>";
    assert(svrf_validate("INCLUDE not-opened",18,&opts,&r)==SVRF_OK && !svrf_diagnostic_count(r)); svrf_free(r);
}
typedef struct { size_t reads; int unexpected; } Recorder;
static svrf_status resolve(void *ctx,svrf_string path,svrf_string *bytes,svrf_string *identity) {
    static const char *const names[]={"mid","leaf","expr","again","cycle","defs"};
    static const char *const text[]={"INCLUDE leaf","// check\r\nINT M < LIMIT","(2 + 3) * 4",
        "INCLUDE leaf","INCLUDE cycle","LAYER EXTRA 2"};
    size_t i;
    Recorder *rec=ctx; rec->reads++;
    for (i=0;i<sizeof(names)/sizeof(*names);i++) if (path.size==strlen(names[i])&&!memcmp(path.data,names[i],path.size)) {
        *bytes=(svrf_string){text[i],strlen(text[i])}; *identity=path; return SVRF_OK;
    }
    rec->unexpected++; return SVRF_IO_ERROR;
}
static void includes(void) {
    Recorder rec={0};
    svrf_validation_options v={0};
    svrf_result *r;
    const char *src="VARIABLE LIMIT (\r\nINCLUDE expr\r\n)\nLAYER M 1\nR {\nINCLUDE mid\nINCLUDE again\n}\n"
                    "#DECRYPT\r\nINCLUDE defs\r\n#ENDCRYPT\n";
    svrf_location loc; const svrf_value *rule,*op; const svrf_diagnostic *diag;
    size_t i;
    v.reader=resolve; v.reader_context=&rec; v.filename="root.15a"; v.parser.strict=1;
    assert(svrf_validate(src,strlen(src),&v,&r)==SVRF_OK);
    assert(svrf_valid(r) && svrf_diagnostic_count(r)==0);
    assert(rec.reads==5 && rec.unexpected==0);
    assert(svrf_input(r).size==strlen(src));
    rule=statement(r,2); assert(svrf_count(svrf_field(rule,"body"))==2);
    for (i=0;i<2;i++) {
        op=svrf_at(svrf_field(rule,"body"),i);
        loc=svrf_locate(r,svrf_node_span(op));
        assert(loc.span.begin.line==2 && loc.span.begin.column==1 && loc.span.begin.offset==10);
        assert(loc.include_depth==2 && loc.include_stack[1].size==(i ? 5u : 3u));
        assert(loc.filename.size==4 && !memcmp(loc.filename.data,"leaf",4));
        assert(loc.source.size==13 && !memcmp(loc.source.data,"INT M < LIMIT",13));
    }
    assert(eq(svrf_field(statement(r,3),"content"),"INCLUDE defs"));
    assert(eq(svrf_field(svrf_at(svrf_field(statement(r,3),"body"),0),"name"),"EXTRA")); svrf_free(r);
    src="/*\nINCLUDE missing\n*/\n// INCLUDE ignored\nLAYER M 1\n";
    assert(svrf_validate(src,strlen(src),&v,&r)==SVRF_OK && !svrf_valid(r));
    diag=svrf_diagnostic_at(r,0); assert(!strcmp(diag->code,"validation.include.missing_file") && diag->origin.span.begin.line==2); svrf_free(r);
    v.ignore_commented_includes=1; assert(svrf_validate(src,strlen(src),&v,&r)==SVRF_OK && svrf_valid(r)); svrf_free(r);
    src="INCLUDE cycle\nLAYER M 1";
    assert(svrf_validate(src,strlen(src),&v,&r)==SVRF_OK && !svrf_valid(r));
    assert(!strcmp(svrf_diagnostic_at(r,0)->code,"validation.include.cycle")); svrf_free(r);
    src="#ENCRYPT\n|\nINCLUDE missing\n#ENDCRYPT\nVARIABLE NAMES\nINCLUDE cell-list\n";
    rec.reads=0;
    assert(svrf_validate(src,strlen(src),&v,&r)==SVRF_OK && rec.reads==0); svrf_free(r);
    src="#ENCRYPT\nLAYER M 1\n|\nINCLUDE missing\n#ENDCRYPT\n";
    assert(svrf_validate(src,strlen(src),&v,&r)==SVRF_PARSE_ERROR && rec.reads==0); svrf_free(r);
    src="#ENCRYPT\nabc@!xyz\nINCLUDE missing\n#ENDCRYPT\nLAYER M 1";
    assert(svrf_validate(src,strlen(src),&v,&r)==SVRF_OK && rec.reads==0);
    assert(eq(svrf_field(statement(r,0),"parse_status"),"opaque")); svrf_free(r);
    src="#PRAGMA ENV SVRF_SYNTHETIC_TEST_INCLUDE defs\nINCLUDE $SVRF_SYNTHETIC_TEST_INCLUDE\n";
    assert(svrf_validate(src,strlen(src),&v,&r)==SVRF_OK && svrf_valid(r));
    assert(eq(svrf_field(statement(r,1),"name"),"EXTRA")); svrf_free(r);
    src="LAYER DRC:1 2\nINCLUDE:FLAG { DRC:1 NOT INTERACT DRC:1 }";
    rec.reads=0;
    assert(svrf_validate(src,strlen(src),&v,&r)==SVRF_OK && svrf_valid(r) && !rec.reads);
    assert(eq(svrf_field(statement(r,1),"name"),"INCLUDE:FLAG"));
    assert(eq(svrf_field(svrf_at(svrf_field(statement(r,1),"body"),0),"op"),"NOT INTERACT")); svrf_free(r);
}
int main(void) {
    svrf_result *r=NULL;
    svrf_options strict={1,0};
    char buf[]="// \xe2\x98\x83\r\ncheck.2.1:0.2V__1.250V {\r@ test ^Ref\rINT A < .2\r}\n";
    const svrf_value *rule,*op,*cs;
    svrf_span s;
    svrf_string source;
    const char *wrappers="#DECRYPT\r\n\r\nlayer a 1\r\n\r\n  #ENDCRYPT\r#ENCRYPT\n|!%%/\n#ENDCRYPT";
    assert(svrf_parse(buf,strlen(buf),&strict,&r)==SVRF_OK);
    memset(buf,0,sizeof(buf));
    assert(svrf_diagnostic_count(r)==0);
    rule=statement(r,0); assert(!strcmp(svrf_node_kind(rule),"RuleCheckBlock"));
    assert(eq(svrf_field(rule,"name"),"CHECK.2.1:0.2V__1.250V"));
    s=svrf_node_span(rule); assert(s.begin.byte==8 && s.begin.offset==6 && s.begin.line==2 && s.begin.column==1);
    source=svrf_source(r,s); assert(source.size>20 && source.data[0]=='c' && source.data[source.size-1]=='}');
    assert(eq(svrf_field(svrf_at(svrf_at(svrf_field(rule,"comments"),0),1),"name"),"Ref"));
    op=svrf_at(svrf_field(rule,"body"),0); assert(eq(svrf_field(op,"op"),"INT"));
    cs=svrf_at(svrf_field(op,"constraints"),0); assert(eq(svrf_field(svrf_field(cs,"value"),"value"),".2"));
    svrf_free(r);
    assert(svrf_parse(wrappers,strlen(wrappers),NULL,&r)==SVRF_OK);
    assert(eq(svrf_field(statement(r,0),"content"),"\r\nlayer a 1\r\n"));
    assert(eq(svrf_field(statement(r,0),"parse_status"),"plaintext"));
    assert(svrf_node_span(svrf_at(svrf_field(statement(r,0),"body"),0)).begin.line==3);
    assert(eq(svrf_field(statement(r,1),"parse_status"),"opaque")); svrf_free(r);
    assert(svrf_parse("|",1,NULL,&r)==SVRF_LEX_ERROR); assert(svrf_diagnostic_count(r)==1); svrf_free(r);
    assert(svrf_parse("x = (2",6,&strict,&r)==SVRF_PARSE_ERROR); svrf_free(r);
    assert(svrf_parse("x = (2",6,NULL,&r)==SVRF_OK); assert(svrf_diagnostic_count(r)==1); svrf_free(r);
    assert(svrf_parse(NULL,0,NULL,&r)==SVRF_OK); assert(svrf_count(svrf_field(svrf_root(r),"statements"))==0); svrf_free(r);
    assert(svrf_parse(NULL,1,NULL,&r)==SVRF_BAD_ARGUMENT && r==NULL); svrf_free(NULL);
    { const char link[]="SCONNECT A B LINK \"vdd\" ABUT ALSO";
      assert(svrf_parse(link,sizeof(link)-1,NULL,&r)==SVRF_OK);
      assert(eq(svrf_field(statement(r,0),"link_name"),"vdd"));
      assert(svrf_boolean(svrf_field(statement(r,0),"abut_also"))); svrf_free(r); }
    { const char grouped[]="LVS FILTER [PERP PERP PERP PERP PERP PERP PERP PERP]";
      assert(svrf_parse(grouped,sizeof(grouped)-1,NULL,&r)==SVRF_OK);
      assert(eq(svrf_at(svrf_field(statement(r,0),"arguments"),0),
          "[ PERPENDICULAR PERPENDICULAR PERPENDICULAR PERPENDICULAR PERPENDICULAR PERPENDICULAR PERPENDICULAR PERPENDICULAR ]")); svrf_free(r); }
    includes();
    policy_tests();
    { const char mixed[]="R {\nTMP = EXTENT\nM NOT INTERACT OTHER\n}\n"
          "A = SIZE M BY GRID*2\nLAYER UP 1\nLAYER MAP 3 DATATYPE 0 2\nSOURCE SYSTEM SPICE\nPRECISION 1000\n"
          "B = DFM COPY\n  (EXT M < LIM)\n  (INT M < LIM)\n  OTHER\nLAYER LAST 4";
      const svrf_value *stmts,*copy;
      assert(svrf_parse(mixed,sizeof(mixed)-1,&strict,&r)==SVRF_OK);
      stmts=svrf_field(svrf_root(r),"statements"); assert(svrf_count(stmts)==8);
      assert(svrf_count(svrf_field(statement(r,0),"body"))==2);
      assert(!strcmp(svrf_node_kind(statement(r,2)),"LayerDef") && !strcmp(svrf_node_kind(statement(r,3)),"LayerMap"));
      assert(svrf_count(svrf_field(statement(r,4),"keywords"))==3 && eq(svrf_at(svrf_field(statement(r,5),"keywords"),0),"PRECISION"));
      copy=svrf_field(statement(r,6),"expression");
      assert(eq(svrf_field(copy,"op"),"DFM COPY") && svrf_count(svrf_field(copy,"operands"))==3); svrf_free(r); }
    { const char dev[]="DEVICE PART SEED PIN(G) <AUX>\n  [PROPERTY VAL\n VAL = 1\n]\n";
      assert(svrf_parse(dev,sizeof(dev)-1,&strict,&r)==SVRF_OK && svrf_diagnostic_count(r)==0);
      assert(!strcmp(svrf_node_kind(statement(r,0)),"Device") && !strcmp(svrf_node_kind(statement(r,1)),"PropertyBlock"));
      svrf_free(r); }
    { const char ruletext[]="R {\n A = EXT M < 1 ABUT == 1 REGION EXTENTS\n"
          " B = DFM PROPERTY BASE\n [ VAL = AREA(BASE) ]\n M NOT INSIDE EDGE N\n"
          " C = DFM PROPERTY BASE\n [ AREA_VAL = AREA(BASE) ] > 0\n (M AND AUX) NOT INSIDE EDGE N\n}";
      const svrf_value *body,*mods;
      assert(svrf_parse(ruletext,sizeof(ruletext)-1,&strict,&r)==SVRF_OK);
      body=svrf_field(statement(r,0),"body"); assert(svrf_count(body)==5);
      mods=svrf_field(svrf_field(svrf_at(body,0),"expression"),"modifiers");
      assert(eq(svrf_at(mods,svrf_count(mods)-1),"REGION EXTENTS"));
      assert(eq(svrf_field(svrf_at(body,2),"op"),"NOT INSIDE EDGE"));
      assert(eq(svrf_field(svrf_at(body,4),"op"),"NOT INSIDE EDGE")); svrf_free(r); }
    { const char clauses[]="R {\nA = DFM DV M < 2\n  DVPARAMS BASE P 0 Q 1 SYNC > 0\n"
          "DENSITY M < 1 WINDOW 4 STEP 2\n RDB out.txt\n"
          "A NOT INSIDE M\n NOT RECTANGLE A ORTHOGONAL ONLY\n"
          "D = DFM COPY A M\n  D AND M\nDFM SPACE M < 1 BY INT\nDFM SPACE M < 2 BY INT\n}";
      const svrf_value *body;
      assert(svrf_parse(clauses,sizeof(clauses)-1,&strict,&r)==SVRF_OK);
      body=svrf_field(statement(r,0),"body");
      assert(svrf_count(body)==8);
      assert(eq(svrf_field(svrf_field(svrf_at(body,0),"expression"),"op"),"DFM DV"));
      assert(eq(svrf_field(svrf_at(body,1),"op"),"DENSITY") && eq(svrf_field(svrf_at(body,5),"op"),"AND"));
      svrf_free(r); }
    { const char choice[]="VARIABLE V COND ? NS:POS : NS::NEG\n"
          "X = DFM PROPERTY M [ P = (COUNT(M) == 1)\n ? FOO(1)\n : BAR(2) ] > 0";
      const svrf_value *v,*arms,*property_op;
      assert(svrf_parse(choice,sizeof(choice)-1,&strict,&r)==SVRF_OK && svrf_diagnostic_count(r)==0);
      v=svrf_at(svrf_field(statement(r,0),"values"),0); assert(eq(svrf_field(v,"op"),"?:"));
      arms=svrf_field(v,"right"); assert(eq(svrf_field(svrf_field(arms,"left"),"name"),"NS:POS"));
      assert(eq(svrf_field(svrf_field(arms,"right"),"name"),"NS::NEG"));
      property_op=svrf_field(statement(r,1),"expression"); v=svrf_at(svrf_field(property_op,"modifiers"),0);
      assert(eq(svrf_field(svrf_field(v,"expr"),"op"),"?:")); svrf_free(r); }
    { const char choices[]="X = FLAG ? NS:NAME ? A : B : C\nY = FLAG ? A:B ? C:D\nZ = FLAG ? A ? B:C:D";
      const svrf_value *arms,*nested;
      assert(svrf_parse(choices,sizeof(choices)-1,&strict,&r)==SVRF_OK);
      arms=svrf_field(svrf_field(statement(r,0),"expression"),"right");
      nested=svrf_field(arms,"left"); assert(eq(svrf_field(svrf_field(nested,"left"),"name"),"NS:NAME"));
      assert(eq(svrf_field(svrf_field(arms,"right"),"name"),"C"));
      arms=svrf_field(svrf_field(statement(r,1),"expression"),"right");
      assert(eq(svrf_field(svrf_field(arms,"left"),"name"),"A") && eq(svrf_field(svrf_field(arms,"right"),"op"),"?:"));
      arms=svrf_field(svrf_field(statement(r,2),"expression"),"right");
      assert(eq(svrf_field(svrf_field(arms,"left"),"op"),"?:") && eq(svrf_field(svrf_field(arms,"right"),"name"),"D")); svrf_free(r); }
    { const char embedded[]="DMACRO ARGS X Y { COPY X }\nLAYER M 1\nLAYER N 2\n"
          "R {\n A = DFM DV OVERRIDE\n   CMACRO ARGS M N\n"
          " B = OR\n    (COPY M)\n    (COPY N)\n (M AND N) NOT INTERACT A\n}";
      const svrf_value *body,*override,*call,*combined;
      assert(svrf_validate(embedded,sizeof(embedded)-1,NULL,&r)==SVRF_OK && svrf_valid(r));
      body=svrf_field(statement(r,3),"body"); assert(svrf_count(body)==3);
      override=svrf_field(svrf_at(body,0),"expression"); assert(eq(svrf_field(override,"op"),"DFM DV OVERRIDE"));
      call=svrf_at(svrf_field(override,"operands"),0);
      assert(!strcmp(svrf_node_kind(call),"MacroCall") && eq(svrf_field(call,"name"),"ARGS") && svrf_count(svrf_field(call,"arguments"))==2);
      combined=svrf_field(svrf_at(body,1),"expression"); assert(eq(svrf_field(combined,"op"),"OR"));
      assert(eq(svrf_field(svrf_field(combined,"right"),"op"),"COPY"));
      assert(eq(svrf_field(svrf_at(body,2),"op"),"NOT INTERACT")); svrf_free(r); }
    puts("Native API tests passed."); return 0;
}
