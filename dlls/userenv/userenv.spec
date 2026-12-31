138 stdcall @(long str str str str long str long long str str long) USERENV_138

@ stdcall CreateAppContainerProfile(wstr wstr wstr ptr long ptr)
@ stdcall CreateEnvironmentBlock(ptr ptr long)
@ stdcall DeleteAppContainerProfile(wstr)
@ stdcall DeriveAppContainerSidFromAppContainerName(wstr ptr)
@ stdcall DestroyEnvironmentBlock(ptr)
@ stdcall EnterCriticalPolicySection(long)
@ stdcall ExpandEnvironmentStringsForUserA(ptr str ptr long)
@ stdcall ExpandEnvironmentStringsForUserW(ptr wstr ptr long)
@ stdcall GetAllUsersProfileDirectoryA(ptr ptr)
@ stdcall GetAllUsersProfileDirectoryW(ptr ptr)
@ stdcall GetAppliedGPOListW(long wstr ptr ptr ptr)
@ stdcall GetDefaultUserProfileDirectoryA(ptr ptr)
@ stdcall GetDefaultUserProfileDirectoryW(ptr ptr)
@ stdcall GetProfilesDirectoryA(ptr ptr)
@ stdcall GetProfilesDirectoryW(ptr ptr)
@ stdcall GetProfileType(ptr)
@ stdcall GetUserProfileDirectoryA(ptr ptr ptr)
@ stdcall GetUserProfileDirectoryW(ptr ptr ptr)
@ stdcall LeaveCriticalPolicySection(ptr)
@ stdcall LoadUserProfileA(ptr ptr)
@ stdcall LoadUserProfileW(ptr ptr)
@ stdcall RegisterGPNotification(long long)
@ stdcall UnloadUserProfile(ptr ptr)
@ stdcall UnregisterGPNotification(long)

# MyOS (0274): Windows 11 has these without a name; here they were free and other functions got their numbers
104 stub -noname ordinal_104
122 stub -noname ordinal_122
135 stub -noname ordinal_135
137 stub -noname ordinal_137
139 stub -noname ordinal_139
175 stub -noname ordinal_175
202 stub -noname ordinal_202
203 stub -noname ordinal_203
206 stub -noname ordinal_206
207 stub -noname ordinal_207
208 stub -noname ordinal_208
209 stub -noname ordinal_209
210 stub -noname ordinal_210
211 stub -noname ordinal_211
212 stub -noname ordinal_212
213 stub -noname ordinal_213
214 stub -noname ordinal_214
217 stub -noname ordinal_217
218 stub -noname ordinal_218
219 stub -noname ordinal_219
