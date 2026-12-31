100 stdcall DwmpDxGetWindowSharedSurface(long int64 long long ptr ptr ptr)
101 stdcall DwmpDxUpdateWindowSharedSurface(long int64 long long ptr)
102 stdcall DwmEnableComposition(long)
103 stub -noname DwmpRestartComposition
104 stub -noname DwmpSetColorizationColor
105 stub -noname DwmpStartOrStopFlip3D
106 stub -noname DwmpIsCompositionCapable
107 stub -noname DwmpGetGlobalState
108 stub -noname DwmpEnableRedirection
109 stub -noname DwmpOpenGraphicsStream
110 stub -noname DwmpCloseGraphicsStream
112 stub -noname DwmpSetGraphicsStreamTransformHint
113 stub -noname DwmpActivateLivePreview
114 stub -noname DwmpQueryThumbnailType
115 stub -noname DwmpStartupViaUserInit
118 stub -noname DwmpGetAssessment
119 stub -noname DwmpGetAssessmentUsage
120 stub -noname DwmpSetAssessmentUsage
121 stub -noname DwmpIsSessionDWM
124 stub -noname DwmpRegisterThumbnail
125 stdcall DwmpDxBindSwapChain(long ptr)
126 stdcall DwmpDxUnbindSwapChain(long ptr)
127 stdcall -noname DwmpGetColorizationParameters(ptr)
128 stdcall DwmpDxgiIsThreadDesktopComposited(ptr)
129 stub -noname DwmpDxgiDisableRedirection
130 stub -noname DwmpDxgiEnableRedirection
131 stub -noname DwmpSetColorizationParameters
132 stub -noname DwmpGetCompositionTimingInfoEx
133 stdcall DwmpDxUpdateWindowRedirectionBltSurface(long ptr)
134 stub -noname DwmpDxSetContentHostingInformation
135 stub DwmpRenderFlick
136 stub DwmpAllocateSecurityDescriptor
137 stub DwmpFreeSecurityDescriptor
138 stub @
139 stub @
140 stub @
141 stub @
142 stub @
143 stub DwmpEnableDDASupport
144 stub @
145 stub @
146 stub @
147 stub @
148 stub @
150 stub @
151 stub @
152 stub @
153 stub @
154 stub @
155 stub @
156 stub DwmTetherTextContact
157 stub @
158 stub @
159 stub @
160 stub @
161 stub @
162 stub @
163 stub @
164 stub @

# @ stdcall -private DllCanUnloadNow()
# @ stdcall -private DllGetClassObject(ptr ptr ptr)
@ stdcall DwmAttachMilContent(long)
@ stdcall DwmDefWindowProc(long long long long ptr)
@ stdcall DwmDetachMilContent(long)
@ stdcall DwmEnableBlurBehindWindow(ptr ptr)
@ stdcall DwmEnableMMCSS(long)
@ stdcall DwmExtendFrameIntoClientArea(long ptr)
@ stdcall DwmFlush()
@ stdcall DwmGetColorizationColor(ptr ptr)
@ stdcall DwmGetCompositionTimingInfo(long ptr)
@ stdcall DwmGetGraphicsStreamClient(long ptr)
@ stdcall DwmGetGraphicsStreamTransformHint(long ptr)
@ stdcall DwmGetTransportAttributes(ptr ptr ptr)
@ stdcall DwmGetWindowAttribute(ptr long ptr long)
@ stdcall DwmInvalidateIconicBitmaps(ptr)
@ stdcall DwmIsCompositionEnabled(ptr)
@ stub DwmModifyPreviousDxFrameDuration
@ stub DwmQueryThumbnailSourceSize
@ stdcall DwmRegisterThumbnail(long long ptr)
# @ stub DwmRenderGesture
@ stub DwmSetDxFrameDuration
@ stdcall DwmSetIconicLivePreviewBitmap(long long ptr long)
@ stdcall DwmSetIconicThumbnail(long long long)
@ stdcall DwmSetPresentParameters(ptr ptr)
@ stdcall DwmSetWindowAttribute(long long ptr long)
@ stdcall DwmShowContact(long long)
# @ stub DwmTetherContact
# @ stub DwmTransitionOwnedWindow
@ stdcall DwmUnregisterThumbnail(long)
@ stdcall DwmUpdateThumbnailProperties(ptr ptr)

# MyOS (0274): Windows 11 has these without a name; here they were free and other functions got their numbers
165 stub -noname ordinal_165
166 stub -noname ordinal_166
167 stub -noname ordinal_167
168 stub -noname ordinal_168
169 stub -noname ordinal_169
170 stub -noname ordinal_170
171 stub -noname ordinal_171
172 stub -noname ordinal_172
173 stub -noname ordinal_173
174 stub -noname ordinal_174
175 stub -noname ordinal_175
176 stub -noname ordinal_176
177 stub -noname ordinal_177
178 stub -noname ordinal_178
179 stub -noname ordinal_179
180 stub -noname ordinal_180
181 stub -noname ordinal_181
182 stub -noname ordinal_182
184 stub -noname ordinal_184
185 stub -noname ordinal_185
186 stub -noname ordinal_186
187 stub -noname ordinal_187
188 stub -noname ordinal_188
189 stub -noname ordinal_189
190 stub -noname ordinal_190
191 stub -noname ordinal_191
192 stub -noname ordinal_192
193 stub -noname ordinal_193
194 stub -noname ordinal_194
195 stub -noname ordinal_195
196 stub -noname ordinal_196
197 stub -noname ordinal_197
199 stub -noname ordinal_199
200 stub -noname ordinal_200
201 stub -noname ordinal_201
202 stub -noname ordinal_202
203 stub -noname ordinal_203
204 stub -noname ordinal_204
