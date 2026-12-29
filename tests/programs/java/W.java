// Copyright (C) 2019 Intel Corporation.  All rights reserved.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception

import java.util.*;
import java.util.stream.*;
public class W {
  // --- an expression language: lexer, parser, AST walk
  interface N { long ev(Map<String,Long> e); }
  record Num(long v) implements N { public long ev(Map<String,Long> e){return v;} }
  record Var(String n) implements N { public long ev(Map<String,Long> e){return e.getOrDefault(n,0L);} }
  record Bin(char o,N a,N b) implements N { public long ev(Map<String,Long> e){ long x=a.ev(e),y=b.ev(e);
    return switch(o){case '+'->x+y;case '-'->x-y;case '*'->x*y;default->y==0?0:x/y;};} }
  static final class P { final String s; int i; P(String s){this.s=s;}
    char c(){ while(i<s.length()&&Character.isWhitespace(s.charAt(i)))i++; return i<s.length()?s.charAt(i):0; }
    N e(){ N a=t(); for(char o;(o=c())=='+'||o=='-';){i++;a=new Bin(o,a,t());} return a; }
    N t(){ N a=f(); for(char o;(o=c())=='*'||o=='/';){i++;a=new Bin(o,a,f());} return a; }
    N f(){ char c=c(); if(c=='('){i++;N a=e();c();i++;return a;}
      int b=i; if(Character.isDigit(c)){while(i<s.length()&&Character.isDigit(s.charAt(i)))i++;return new Num(Long.parseLong(s.substring(b,i)));}
      while(i<s.length()&&Character.isLetterOrDigit(s.charAt(i)))i++; return new Var(s.substring(b,i)); } }
  static long parse(){ long r=0; Map<String,Long> e=new HashMap<>(); e.put("x",3L);e.put("yy",7L);
    for(int k=0;k<60000;k++){ N n=new P("(x + "+k+") * (yy - 12) / 3 + foo*(2+x*x) - 99").e(); for(int j=0;j<5;j++){e.put("x",(long)j);r+=n.ev(e);} } return r; }
  static long words(){ Random q=new Random(1); Map<String,Integer> m=new HashMap<>(); StringBuilder b=new StringBuilder();
    for(int i=0;i<200000;i++){ b.setLength(0); int l=2+q.nextInt(3); for(int j=0;j<l;j++)b.append((char)('a'+q.nextInt(26))); m.merge(b.toString(),1,Integer::sum);} 
    long h=0; for(String s:new TreeMap<>(m).keySet())h=h*31+s.hashCode()+m.get(s); return h; }
  record Per(String n,int a){}
  static long sort(){ Random q=new Random(2); long h=0; for(int r=0;r<4;r++){ List<Per> l=new ArrayList<>(); for(int i=0;i<50000;i++)l.add(new Per("p"+q.nextInt(9999),q.nextInt(90)));
    l.sort(Comparator.comparing(Per::n).thenComparingInt(Per::a)); h+=l.get(777).a();
    h+=l.stream().filter(p->p.a()>30).collect(Collectors.groupingBy(Per::a,Collectors.counting())).get(40);} return h; }
  static long num(){ int n=160; double[][] a=new double[n][n],b=new double[n][n],c=new double[n][n];
    for(int i=0;i<n;i++)for(int j=0;j<n;j++){a[i][j]=i+j;b[i][j]=i-j;}
    for(int r=0;r<3;r++)for(int i=0;i<n;i++)for(int j=0;j<n;j++){double s=0;for(int k=0;k<n;k++)s+=a[i][k]*b[k][j];c[i][j]=s;}
    boolean[] p=new boolean[3000000]; int t=0; for(int i=2;i<p.length;i++)if(!p[i]){t++;for(long j=(long)i*i;j<p.length;j+=i)p[(int)j]=true;}
    return t+(long)c[7][9]; }
  static long digest() throws Exception { byte[] d=new byte[1<<20]; new Random(3).nextBytes(d); long h=0;
    for(int i=0;i<3;i++){ d=Arrays.copyOf(d,d.length); byte[] x=java.security.MessageDigest.getInstance("SHA-256").digest(d); d[0]=x[0]; h=h*7+x[5]; } return h; }
  public static void main(String[] v) throws Exception {
    System.out.println(switch(v[0]){case "parse"->parse();case "words"->words();case "sort"->sort();case "num"->num();case "digest"->digest();default->0;}); }
}
