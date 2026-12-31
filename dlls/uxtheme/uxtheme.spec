# Undocumented functions - Names derived from debug symbols
1  stdcall -noname QueryThemeServices()
2  stdcall -noname OpenThemeFile(wstr wstr wstr ptr long)
3  stdcall -noname CloseThemeFile(ptr)
4  stdcall -noname ApplyTheme(ptr ptr ptr)
7  stdcall -noname GetThemeDefaults(wstr wstr long wstr long)
8  stdcall -noname EnumThemes(wstr ptr ptr)
9  stdcall -noname EnumThemeColors(wstr wstr long ptr)
10 stdcall -noname EnumThemeSizes(wstr wstr long ptr)
11 stdcall -noname ParseThemeIniFile(wstr wstr ptr ptr)
13 stub -noname DrawNCPreview
14 stub -noname RegisterDefaultTheme
15 stub -noname DumpLoadedThemeToTextFile
16 stub -noname OpenThemeDataFromFile
17 stub -noname OpenThemeFileFromData
18 stub -noname GetThemeSysSize96
19 stub -noname GetThemeSysFont96
20 stub -noname SessionAllocate
21 stub -noname SessionFree
22 stub -noname ThemeHooksOn
23 stub -noname ThemeHooksOff
24 stub -noname AreThemeHooksActive
25 stub -noname GetCurrentChangeNumber
26 stub -noname GetNewChangeNumber
27 stub -noname SetGlobalTheme
28 stub -noname GetGlobalTheme
29 stdcall -noname CheckThemeSignature(wstr)
30 stub -noname LoadTheme
31 stub -noname InitUserTheme
32 stub -noname InitUserRegistry
33 stub -noname ReestablishServerConnection
34 stdcall -noname ThemeHooksInstall()
35 stdcall -noname ThemeHooksRemove()
36 stub -noname RefreshThemeForTS
43 stub -noname ClassicGetSystemMetrics
44 stub -noname ClassicSystemParametersInfoA
45 stub -noname ClassicSystemParametersInfoW
46 stub -noname ClassicAdjustWindowRectEx
47 stdcall DrawThemeBackgroundEx(ptr ptr long long ptr ptr)
48 stub -noname GetThemeParseErrorInfo
49 stdcall -noname OpenNcThemeData(ptr wstr)
60 stub -noname CreateThemeDataFromObjects
61 stdcall OpenThemeDataEx(ptr wstr long)
62 stub -noname ServerClearStockObjects
63 stub -noname MarkSelection
104 stdcall -noname RefreshImmersiveColorPolicyState()
132 stdcall -noname ShouldAppsUseDarkMode()
133 stdcall -noname AllowDarkModeForWindow(ptr long)
135 stdcall -noname SetPreferredAppMode(long)
136 stdcall -noname FlushMenuThemes()
137 stdcall -noname IsDarkModeAllowedForWindow(ptr)
138 stdcall -noname ShouldSystemUseDarkMode()

# Standard functions
@ stdcall BeginBufferedAnimation(ptr ptr ptr long ptr ptr ptr ptr)
@ stdcall BeginBufferedPaint(ptr ptr long ptr ptr)
@ stdcall BufferedPaintClear(ptr ptr)
@ stdcall BufferedPaintInit()
@ stdcall BufferedPaintRenderAnimation(ptr ptr)
@ stdcall BufferedPaintSetAlpha(ptr ptr long)
@ stdcall BufferedPaintStopAllAnimations(ptr)
@ stdcall BufferedPaintUnInit()
@ stdcall CloseThemeData(ptr)
@ stdcall DrawThemeBackground(ptr ptr long long ptr ptr)
@ stdcall DrawThemeEdge(ptr ptr long long ptr long long ptr)
@ stdcall DrawThemeIcon(ptr ptr long long ptr ptr long)
@ stdcall DrawThemeParentBackground(ptr ptr ptr)
@ stdcall DrawThemeParentBackgroundEx(ptr ptr long ptr)
@ stdcall DrawThemeText(ptr ptr long long wstr long long long ptr)
@ stdcall DrawThemeTextEx(ptr ptr long long wstr long long ptr ptr)
@ stdcall EnableThemeDialogTexture(ptr long)
@ stdcall EnableTheming(long)
@ stdcall EndBufferedAnimation(ptr long)
@ stdcall EndBufferedPaint(ptr long)
@ stdcall GetBufferedPaintBits(ptr ptr ptr)
@ stdcall GetBufferedPaintDC(ptr)
@ stdcall GetBufferedPaintTargetDC(ptr)
@ stdcall GetBufferedPaintTargetRect(ptr ptr)
@ stdcall GetCurrentThemeName(ptr long ptr long ptr long)
@ stdcall GetThemeAnimationProperty(ptr long long long ptr long ptr)
@ stdcall GetThemeAnimationTransform(ptr long long long ptr long ptr)
@ stdcall GetThemeAppProperties()
@ stdcall GetThemeBackgroundContentRect(ptr ptr long long ptr ptr)
@ stdcall GetThemeBackgroundExtent(ptr ptr long long ptr ptr)
@ stdcall GetThemeBackgroundRegion(ptr ptr long long ptr ptr)
@ stdcall GetThemeBitmap(ptr long long long long ptr)
@ stdcall GetThemeBool(ptr long long long ptr)
@ stdcall GetThemeColor(ptr long long long ptr)
@ stdcall GetThemeDocumentationProperty(wstr wstr wstr long)
@ stdcall GetThemeEnumValue(ptr long long long ptr)
@ stdcall GetThemeFilename(ptr long long long wstr long)
@ stdcall GetThemeFont(ptr ptr long long long ptr)
@ stdcall GetThemeInt(ptr long long long ptr)
@ stdcall GetThemeIntList(ptr long long long ptr)
@ stdcall GetThemeMargins(ptr ptr long long long ptr ptr)
@ stdcall GetThemeMetric(ptr ptr long long long ptr)
@ stdcall GetThemePartSize(ptr ptr long long ptr long ptr)
@ stdcall GetThemePosition(ptr long long long ptr)
@ stdcall GetThemePropertyOrigin(ptr long long long ptr)
@ stdcall GetThemeRect(ptr long long long ptr)
@ stdcall GetThemeStream(ptr long long long ptr ptr ptr)
@ stdcall GetThemeString(ptr long long long wstr long)
@ stdcall GetThemeSysBool(ptr long)
@ stdcall GetThemeSysColor(ptr long)
@ stdcall GetThemeSysColorBrush(ptr long)
@ stdcall GetThemeSysFont(ptr long ptr)
@ stdcall GetThemeSysInt(ptr long ptr)
@ stdcall GetThemeSysSize(ptr long)
@ stdcall GetThemeSysString(ptr long wstr long)
@ stdcall GetThemeTextExtent(ptr ptr long long wstr long long ptr ptr)
@ stdcall GetThemeTextMetrics(ptr ptr long long ptr)
@ stdcall GetThemeTimingFunction(ptr long ptr long ptr)
@ stdcall GetThemeTransitionDuration(ptr long long long long ptr)
@ stdcall GetWindowTheme(ptr)
@ stdcall HitTestThemeBackground(ptr long long long long ptr long int64 ptr)
@ stdcall IsAppThemed()
@ stdcall IsCompositionActive()
@ stdcall IsThemeActive()
@ stdcall IsThemeBackgroundPartiallyTransparent(ptr long long)
@ stdcall IsThemeDialogTextureEnabled(ptr)
@ stdcall IsThemePartDefined(ptr long long)
@ stdcall OpenThemeData(ptr wstr)
@ stdcall OpenThemeDataForDpi(ptr wstr long)
@ stdcall SetThemeAppProperties(long)
@ stdcall SetWindowTheme(ptr wstr wstr)
@ stdcall SetWindowThemeAttribute(ptr long ptr long)

# MyOS (0274): Windows 11 has these without a name; here they were free and other functions got their numbers
50 stub -noname ordinal_50
64 stub -noname ordinal_64
65 stub -noname ordinal_65
66 stub -noname ordinal_66
67 stub -noname ordinal_67
68 stub -noname ordinal_68
69 stub -noname ordinal_69
72 stub -noname ordinal_72
73 stub -noname ordinal_73
74 stdcall -noname GetThemeClass(ptr ptr long)
75 stub -noname ordinal_75
76 stub -noname ordinal_76
77 stub -noname ordinal_77
78 stub -noname ordinal_78
79 stub -noname ordinal_79
80 stub -noname ordinal_80
81 stub -noname ordinal_81
82 stub -noname ordinal_82
83 stub -noname ordinal_83
84 stub -noname ordinal_84
85 stub -noname ordinal_85
86 stub -noname ordinal_86
87 stub -noname ordinal_87
88 stub -noname ordinal_88
90 stub -noname ordinal_90
91 stub -noname ordinal_91
92 stub -noname ordinal_92
93 stub -noname ordinal_93
94 stub -noname ordinal_94
96 stub -noname ordinal_96
97 stub -noname ordinal_97
99 stub -noname ordinal_99
100 stub -noname ordinal_100
101 stub -noname ordinal_101
102 stub -noname ordinal_102
105 stub -noname ordinal_105
106 stub -noname ordinal_106
107 stub -noname ordinal_107
108 stub -noname ordinal_108
109 stub -noname ordinal_109
110 stub -noname ordinal_110
111 stub -noname ordinal_111
112 stub -noname ordinal_112
113 stub -noname ordinal_113
115 stub -noname ordinal_115
116 stub -noname ordinal_116
117 stub -noname ordinal_117
118 stub -noname ordinal_118
119 stub -noname ordinal_119
122 stub -noname ordinal_122
123 stub -noname ordinal_123
124 stub -noname ordinal_124
125 stub -noname ordinal_125
126 stub -noname ordinal_126
127 stub -noname ordinal_127
128 stub -noname ordinal_128
130 stub -noname ordinal_130
131 stub -noname ordinal_131
139 stub -noname ordinal_139
140 stub -noname ordinal_140
141 stub -noname ordinal_141
142 stub -noname ordinal_142
143 stub -noname ordinal_143
144 stub -noname ordinal_144
145 stub -noname ordinal_145
